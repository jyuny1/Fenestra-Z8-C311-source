/* SPDX-License-Identifier: GPL-3.0-only */
/* af_assist frontend: Z8Mouldes toggles for AF Focus Peaking (Plan A),
 * permanent Focus Distance Indicator / PDAF DoF Indicator (with dynamic
 * Style C RGBA PNG bar swap), and 3-lens underwater Focus Limiter. */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"
#include "fenestra_machine.h"
#include "dof_icons.h"

#define AF_ASSIST_FLAGS_ADDR UINT64_C(0x409C1000)
#define AF_ASSIST_SET_ADDR   UINT64_C(0x409C0100)
#define AF_ASSIST_DIST_ADDR  UINT64_C(0x0A032CFF6C) /* 0x0A032CFC50 + 0x31C (mm, ft) */
#define AF_ASSIST_POS_ADDR   UINT64_C(0x0A03B984D4) /* FLENGTH (u32), POS (i32) */
#define AF_ASSIST_MARKER     UINT32_C(0x41464153)   /* "AFAS" */

#define ADDR_ICON_ROOT       UINT64_C(0x0A02F2AB80)
#define ADDR_ICACHE_RING     UINT64_C(0x0A02E8CFF8) /* 300-entry ring decoded PNG cache */
#define ADDR_ICACHE_HUD      UINT64_C(0x0A02E8D048) /* 40-entry pinned HUD PNG cache */
#define ADDR_HUD_PAGE41      UINT64_C(0x0A0282F348) /* Live View Page 0x41 (Focus Dist Bar) */
#define ADDR_MEMCPY          UINT64_C(0x4127A900)
#define PTR_LO               UINT64_C(0x0A00000000)
#define PTR_HI               UINT64_C(0x0A80000000)

enum {
    AF_ASSIST_ROWS = 5u,
    ICON_STOCK_ENTRIES = 6242u,
    ICON_ENTRY_BYTES = 24u,
    ICON_TBL_BYTES = ICON_STOCK_ENTRIES * ICON_ENTRY_BYTES, /* 149808 B */
    ICON_PNG_BASE = 151552u,   /* >= 149808, 4 KiB aligned */
    ICON_PNG_STRIDE = 512u,    /* each Style C RGBA PNG < 460 B */
    ICON_BUF_ALLOC = 155648u,  /* 152 KiB: table + 64B pad + 4 PNGs */
    ICON_COPY_CHUNK = 65536u,
    ICACHE_RING_MAX = 512u,
    ICACHE_HUD_MAX = 128u
};

enum {
    AF_ASSIST_PAGE = 1u,
    AF_ASSIST_ROW = 2u,
    AF_ASSIST_STATUS = AF_ASSIST_ROW + AF_ASSIST_ROWS,
    AF_ASSIST_LENS = AF_ASSIST_STATUS + 1u
};

enum {
    CONFIGURE,
    DECLARE_FLAGS, DECLARE_SET, DECLARE_DIST, DECLARE_POS,
    OPEN_FLAGS, OPEN_SET, OPEN_DIST, OPEN_POS,
    OPEN_MEM, OPEN_MACH, DECLARE_MEMCPY, OPEN_MEMCPY,
    PAGE, READ_FLAGS, READ_DIST, READ_POS,
    ROW, STATUS, LENS_ROW, POLL, WRITE,
    /* Dynamic Style C DoF Indicator PNG swap & cache eviction */
    DOF_READ_ROOT, DOF_SAVE_Q0, DOF_SAVE_Q2,
    DOF_ALLOC_BUF, DOF_WRITE_PNG, DOF_CLEAN_PNG,
    DOF_COPY_TBL, DOF_PATCH_Q0, DOF_PATCH_Q1, DOF_PATCH_Q2,
    DOF_CLEAN_TBL, DOF_SET_ROOT, DOF_BARRIER,
    ICACHE_HEAD, ICACHE_COUNT, ICACHE_NODE_NEXT, ICACHE_NODE_ELEM,
    ICACHE_ELEM_ID, ICACHE_ZAP, ICACHE_BARRIER,
    HUD_READ_ELEMS, HUD_DIRTY_WIDGET, HUD_DIRTY_PAGE, HUD_BARRIER
};

static const char *const row_labels[AF_ASSIST_ROWS] = {
    "AF Focus Peaking",
    "Keep Focus Dist",
    "Focus Limiter",
    "UW Port",
    "Trap Focus"
};
static const char *const dist_short[3] = {
    "OFF", "DST", "DOF"
};
static const char *const port_short[5] = {
    "AIR", "FLT", "H140", "N140", "D230"
};
static const char *const limit_short_60[4] = {
    "OFF", "FAR", "MID", "MAC"
};
static const char *const limit_short_815[4] = {
    "OFF", "HYP", "BND", "INF"
};
static const char *const limit_short_50[4] = {
    "OFF", "16-25", "20-50", "30-Inf"
};
static const char *const trap_short[4] = {
    "OFF", "ULT", "STR", "WDE"
};

static const FxBindingInfo flags_binding_info = {
    .name = "af_assist.flags", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 272u, .address = AF_ASSIST_FLAGS_ADDR
};
static const FxBindingInfo set_binding_info = {
    .name = "af_assist.set", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_AAPCS64,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u, .address = AF_ASSIST_SET_ADDR
};
static const FxBindingInfo dist_binding_info = {
    .name = "af_assist.dist", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 8u, .address = AF_ASSIST_DIST_ADDR
};
static const FxBindingInfo pos_binding_info = {
    .name = "af_assist.pos", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 8u, .address = AF_ASSIST_POS_ADDR
};
static const FxBindingInfo memcpy_binding_info = {
    .name = "af_assist.memcpy", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_U64_8,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u,
    .original = {
        0x20u, 0x00u, 0x80u, 0xf9u, 0x24u, 0x00u, 0x02u, 0x8bu,
        0x05u, 0x00u, 0x02u, 0x8bu, 0x5fu, 0x40u, 0x00u, 0xf1u
    },
    .address = ADDR_MEMCPY
};

static FxSdkClient client;
static uint64_t flags_lease, set_lease, dist_lease, pos_lease;
static uint64_t mem_lease, mach_lease, memcpy_lease;
static uint32_t stage = CONFIGURE;
static uint32_t unavailable, dist_ok, pos_ok, icon_disabled;
static uint32_t row_index, pick_row, pick_value;
static uint32_t flags_val[AF_ASSIST_ROWS];
static uint32_t last_flags[AF_ASSIST_ROWS];
static uint32_t active_lens, last_active_lens;
static uint32_t dist_mm = UINT32_MAX, last_dist_mm = UINT32_MAX;
static uint32_t lens_fl, last_fl;
static int32_t lens_pos, last_pos;
static uint32_t raw_bar, last_raw_bar, synth_bar, last_bar;
static uint32_t trap_fire_cnt, last_trap_fire_cnt;
static uint32_t status_pending, status_shown, lens_pending, lens_shown;
static uint32_t shown[AF_ASSIST_ROWS], revision[AF_ASSIST_ROWS];

/* DoF Style C PNG swap state */
static uint32_t dof_icons_active, dof_want_active;
static uint32_t icon_buf_ready, saved_orig_valid;
static uint64_t icon_mem_handle, icon_native_buf;
static uint32_t icon_base_off;
static uint64_t cur_icon_root, target_icon_root;
static uint64_t saved_orig[8][2];
static uint32_t icon_idx, icon_copy_off;
static uint32_t icache_list_idx, icache_rem;
static uint64_t icache_head, icache_node, icache_next, icache_elem;
static uint64_t hud_elems_ptr;
static uint32_t hud_idx;

static int is_dram_ptr(uint64_t v) { return v >= PTR_LO && v < PTR_HI; }

static int is_dof_icon_id(uint32_t id) {
    return id >= 2390u && id <= 2397u;
}

static void copy_text(char *dst, const char *src, uint32_t cap) {
    uint32_t i = 0u;
    while (i + 1u < cap && src[i]) { dst[i] = src[i]; ++i; }
    while (i < cap) dst[i++] = '\0';
}
static void text(char dst[FX_UI_TEXT], const char *src) { copy_text(dst, src, FX_UI_TEXT); }

static uint32_t append_str(char *dst, uint32_t at, uint32_t cap, const char *s) {
    while (at + 1u < cap && *s) dst[at++] = *s++;
    dst[at] = '\0';
    return at;
}
static uint32_t append_u32(char *dst, uint32_t at, uint32_t cap, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    do { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < 12u);
    while (n > 0u && at + 1u < cap) dst[at++] = tmp[--n];
    dst[at] = '\0';
    return at;
}
static uint32_t append_i32(char *dst, uint32_t at, uint32_t cap, int32_t v) {
    if (v < 0) {
        if (at + 1u < cap) dst[at++] = '-';
        uint32_t mag = (uint32_t)(-(int64_t)v);
        return append_u32(dst, at, cap, mag);
    }
    return append_u32(dst, at, cap, (uint32_t)v);
}

static void status_text(char *out) {
    if (unavailable) { copy_text(out, "Native hooks offline", (uint32_t)FX_UI_TEXT); return; }
    uint32_t cap = (uint32_t)FX_UI_TEXT;
    uint32_t at = 0u;
    at = append_str(out, at, cap, "PK:");
    at = append_str(out, at, cap, flags_val[0] ? "ON" : "OFF");
    at = append_str(out, at, cap, " DIST:");
    at = append_str(out, at, cap, dist_short[flags_val[1] <= 2u ? flags_val[1] : 0u]);
    at = append_str(out, at, cap, " L:");
    if (active_lens == 2u) {
        at = append_str(out, at, cap, limit_short_60[flags_val[2] <= 3u ? flags_val[2] : 0u]);
    } else if (active_lens == 3u) {
        at = append_str(out, at, cap, limit_short_815[flags_val[2] <= 3u ? flags_val[2] : 0u]);
    } else if (active_lens == 5u) {
        at = append_str(out, at, cap, limit_short_50[flags_val[2] <= 3u ? flags_val[2] : 0u]);
    } else {
        at = append_str(out, at, cap, "LOCK");
    }
    at = append_str(out, at, cap, " P:");
    at = append_str(out, at, cap, port_short[flags_val[3] <= 4u ? flags_val[3] : 0u]);
    if (flags_val[4] > 0u) {
        at = append_str(out, at, cap, " TF:");
        at = append_str(out, at, cap, trap_short[flags_val[4] <= 3u ? flags_val[4] : 0u]);
        if (trap_fire_cnt > 0u) {
            at = append_str(out, at, cap, "(");
            at = append_u32(out, at, cap, trap_fire_cnt);
            at = append_str(out, at, cap, ")");
        }
    }
    if (dist_ok) {
        at = append_str(out, at, cap, " D:");
        if (dist_mm == UINT32_MAX) {
            at = append_str(out, at, cap, "N/A");
        } else {
            at = append_u32(out, at, cap, dist_mm);
            at = append_str(out, at, cap, "mm");
        }
    }
}

static void lens_text(char *out) {
    if (unavailable || !pos_ok) { copy_text(out, "N/A", (uint32_t)FX_UI_TEXT); return; }
    uint32_t cap = (uint32_t)FX_UI_TEXT;
    uint32_t at = 0u;
    at = append_str(out, at, cap,
        active_lens == 2u ? "60 " :
        active_lens == 3u ? "8-15 " :
        active_lens == 4u ? "8-15TC " :
        active_lens == 5u ? "Z50MC " : "--- ");
    at = append_str(out, at, cap, "P:");
    at = append_i32(out, at, cap, lens_pos);
    at = append_str(out, at, cap, " B:");
    at = append_u32(out, at, cap, synth_bar);
    at = append_str(out, at, cap, " R:");
    at = append_u32(out, at, cap, raw_bar);
}

static void start_rows(void) {
    if (unavailable) {
        for (uint32_t i = 0u; i < AF_ASSIST_ROWS; ++i) shown[i] = 0u;
    }
    status_pending = 1u;
    lens_pending = 1u;
    stage = ROW;
    row_index = 0u;
}

static void rows_done(void) {
    if (status_pending) stage = STATUS;
    else if (lens_pending) stage = LENS_ROW;
    else stage = POLL;
}

static int refused(FxResult result) { return result == FX_CAPABILITY || result == FX_STATE; }

static FxResult mach_read(const FxServiceModule *api, uint64_t addr, uint32_t bytes) {
    FxMachineRequest req = {.address = addr, .bytes = bytes};
    return fx_sdk_platform(&client, api, FX_BIND_CALL, mach_lease,
                           FX_MACHINE_READ, 0u, &req, (uint32_t)sizeof(req));
}
static FxResult mach_write(const FxServiceModule *api, uint64_t addr, uint32_t bytes, uint64_t value) {
    FxMachineRequest req = {.address = addr, .value = value, .bytes = bytes};
    return fx_sdk_platform(&client, api, FX_BIND_CALL, mach_lease,
                           FX_MACHINE_WRITE, 0u, &req, (uint32_t)sizeof(req));
}
static FxResult mach_clean(const FxServiceModule *api, uint64_t addr, uint32_t bytes) {
    FxMachineRequest req = {.address = addr, .bytes = bytes};
    return fx_sdk_platform(&client, api, FX_BIND_CALL, mach_lease,
                           FX_MACHINE_CLEAN_INVALIDATE, 0u, &req, (uint32_t)sizeof(req));
}
static FxResult mach_barrier(const FxServiceModule *api) {
    FxMachineRequest req = {0};
    return fx_sdk_platform(&client, api, FX_BIND_CALL, mach_lease,
                           FX_MACHINE_BARRIER, 0u, &req, (uint32_t)sizeof(req));
}
static FxResult call_memcpy(const FxServiceModule *api, uint64_t dst, uint64_t src, uint32_t len) {
    uint64_t args[8] = {dst, src, (uint64_t)len, 0u, 0u, 0u, 0u, 0u};
    return fx_sdk_platform(&client, api, FX_BIND_CALL, memcpy_lease,
                           0u, 0u, args, (uint32_t)sizeof(args));
}

static void start_icache_inval(void) {
    icache_list_idx = 0u;
    stage = ICACHE_HEAD;
}
static void advance_icache_list(void) {
    if (++icache_list_idx < 2u) stage = ICACHE_HEAD;
    else stage = ICACHE_BARRIER;
}
static void advance_icache_node(void) {
    if (icache_rem == 0u || !is_dram_ptr(icache_next) || icache_next == icache_head) {
        advance_icache_list();
    } else {
        icache_node = icache_next;
        stage = ICACHE_NODE_NEXT;
    }
}

static void proceed_after_flags(void) {
    if (dist_ok) stage = READ_DIST;
    else if (pos_ok) stage = READ_POS;
    else { stage = ROW; row_index = 0u; }
}

static FxResult take(const FxServiceReply *r) {
    const FxResult result = (FxResult)r->result;
    if (result == FX_BUSY) return FX_OK;

    if (stage == CONFIGURE) {
        if (result != FX_OK && result != FX_STATE) return result;
        stage = DECLARE_FLAGS;
    } else if (stage == DECLARE_FLAGS) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else stage = DECLARE_SET;
    } else if (stage == DECLARE_SET) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else stage = DECLARE_DIST;
    } else if (stage == DECLARE_DIST) {
        dist_ok = (result == FX_OK) ? 1u : 0u;
        stage = DECLARE_POS;
    } else if (stage == DECLARE_POS) {
        pos_ok = (result == FX_OK) ? 1u : 0u;
        stage = OPEN_FLAGS;
    } else if (stage == OPEN_FLAGS) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else { flags_lease = r->value[0]; stage = OPEN_SET; }
    } else if (stage == OPEN_SET) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else {
            set_lease = r->value[0];
            stage = dist_ok ? OPEN_DIST : (pos_ok ? OPEN_POS : OPEN_MEM);
        }
    } else if (stage == OPEN_DIST) {
        if (result == FX_OK) dist_lease = r->value[0]; else dist_ok = 0u;
        stage = pos_ok ? OPEN_POS : OPEN_MEM;
    } else if (stage == OPEN_POS) {
        if (result == FX_OK) pos_lease = r->value[0]; else pos_ok = 0u;
        stage = OPEN_MEM;
    } else if (stage == OPEN_MEM) {
        if (result == FX_OK && r->value[0]) { mem_lease = r->value[0]; stage = OPEN_MACH; }
        else { icon_disabled = 1u; stage = PAGE; }
    } else if (stage == OPEN_MACH) {
        if (result == FX_OK && r->value[0]) { mach_lease = r->value[0]; stage = DECLARE_MEMCPY; }
        else { icon_disabled = 1u; stage = PAGE; }
    } else if (stage == DECLARE_MEMCPY) {
        if (result == FX_OK) stage = OPEN_MEMCPY;
        else { icon_disabled = 1u; stage = PAGE; }
    } else if (stage == OPEN_MEMCPY) {
        if (result == FX_OK && r->value[0]) memcpy_lease = r->value[0];
        else icon_disabled = 1u;
        stage = PAGE;
    } else if (stage == PAGE) {
        if (result != FX_OK) return result;
        if (unavailable) start_rows(); else stage = READ_FLAGS;
    } else if (stage == READ_FLAGS) {
        if (result != FX_OK) return result;
        if (r->bytes != 272u) return FX_INTEGRITY;
        uint32_t raw[68];
        memcpy(raw, r->data, sizeof(raw));
        if (raw[0] == AF_ASSIST_MARKER) {
            flags_val[0] = raw[1] & 1u;
            flags_val[1] = raw[2] <= 2u ? raw[2] : 0u;
            flags_val[2] = raw[8] <= 3u ? raw[8] : 0u;
            flags_val[3] = raw[40] <= 4u ? raw[40] : 0u;
            flags_val[4] = raw[64] <= 3u ? raw[64] : 0u;
            active_lens = raw[9];
            raw_bar = raw[3];
            synth_bar = raw[7];
            trap_fire_cnt = raw[66];
        } else {
            flags_val[0] = 0u; flags_val[1] = 0u; flags_val[2] = 0u; flags_val[3] = 0u; flags_val[4] = 0u;
            active_lens = 0u; raw_bar = 0u; synth_bar = 0u; trap_fire_cnt = 0u;
        }
        if (active_lens != last_active_lens) {
            shown[2] = 0u;
            status_pending = 1u;
            lens_pending = 1u;
            last_active_lens = active_lens;
        }
        if (!status_shown || flags_val[0] != last_flags[0] ||
            flags_val[1] != last_flags[1] || flags_val[2] != last_flags[2] ||
            flags_val[3] != last_flags[3] || flags_val[4] != last_flags[4] ||
            trap_fire_cnt != last_trap_fire_cnt) {
            status_pending = 1u;
        }
        if (!lens_shown || synth_bar != last_bar || raw_bar != last_raw_bar) lens_pending = 1u;

        /* Trigger Style C DoF PNG swap / restore whenever keep_dist enters or leaves DoF (2) */
        uint32_t want = (flags_val[1] == 2u) ? 1u : 0u;
        if (!icon_disabled && want != dof_icons_active) {
            dof_want_active = want;
            stage = DOF_READ_ROOT;
        } else {
            proceed_after_flags();
        }
    } else if (stage == DOF_READ_ROOT) {
        if (result != FX_OK || !r->value[0]) {
            dof_icons_active = dof_want_active;
            proceed_after_flags();
        } else {
            cur_icon_root = r->value[0];
            if (dof_want_active) {
                if (!saved_orig_valid) {
                    icon_idx = 0u;
                    stage = DOF_SAVE_Q0;
                } else if (!icon_buf_ready) {
                    stage = DOF_ALLOC_BUF;
                } else if (is_dram_ptr(cur_icon_root)) {
                    target_icon_root = cur_icon_root;
                    icon_idx = 0u;
                    stage = DOF_PATCH_Q0;
                } else {
                    target_icon_root = icon_native_buf;
                    icon_copy_off = 0u;
                    stage = DOF_COPY_TBL;
                }
            } else {
                /* Restore saved stock entries in-place if icon root is in RAM */
                if (is_dram_ptr(cur_icon_root) && saved_orig_valid) {
                    target_icon_root = cur_icon_root;
                    icon_idx = 0u;
                    stage = DOF_PATCH_Q0;
                } else {
                    dof_icons_active = 0u;
                    start_icache_inval();
                }
            }
        }
    } else if (stage == DOF_SAVE_Q0) {
        if (result != FX_OK) { dof_icons_active = dof_want_active; proceed_after_flags(); }
        else { saved_orig[icon_idx][0] = r->value[0]; stage = DOF_SAVE_Q2; }
    } else if (stage == DOF_SAVE_Q2) {
        if (result != FX_OK) { dof_icons_active = dof_want_active; proceed_after_flags(); }
        else {
            saved_orig[icon_idx][1] = r->value[0];
            if (++icon_idx < 8u) {
                stage = DOF_SAVE_Q0;
            } else {
                saved_orig_valid = 1u;
                stage = icon_buf_ready ? (is_dram_ptr(cur_icon_root) ? DOF_PATCH_Q0 : DOF_COPY_TBL) : DOF_ALLOC_BUF;
                if (stage == DOF_PATCH_Q0) { target_icon_root = cur_icon_root; icon_idx = 0u; }
                else if (stage == DOF_COPY_TBL) { target_icon_root = icon_native_buf; icon_copy_off = 0u; }
            }
        }
    } else if (stage == DOF_ALLOC_BUF) {
        if (result != FX_OK || !r->value[0] || !r->value[1] || r->value[2] < ICON_BUF_ALLOC) {
            icon_disabled = 1u;
            proceed_after_flags();
        } else {
            uint64_t raw = r->value[1];
            uint32_t pad = (uint32_t)((64u - (raw & 63u)) & 63u);
            icon_mem_handle = r->value[0];
            icon_native_buf = raw + pad;
            icon_base_off = pad;
            icon_idx = 0u;
            stage = DOF_WRITE_PNG;
        }
    } else if (stage == DOF_WRITE_PNG) {
        if (result != FX_OK) { icon_disabled = 1u; proceed_after_flags(); }
        else if (++icon_idx >= 5u) stage = DOF_CLEAN_PNG;
    } else if (stage == DOF_CLEAN_PNG) {
        if (result != FX_OK) { icon_disabled = 1u; proceed_after_flags(); }
        else {
            icon_buf_ready = 1u;
            if (is_dram_ptr(cur_icon_root)) {
                target_icon_root = cur_icon_root;
                icon_idx = 0u;
                stage = DOF_PATCH_Q0;
            } else {
                target_icon_root = icon_native_buf;
                icon_copy_off = 0u;
                stage = DOF_COPY_TBL;
            }
        }
    } else if (stage == DOF_COPY_TBL) {
        if (result != FX_OK) { icon_disabled = 1u; proceed_after_flags(); }
        else {
            uint32_t rem = ICON_TBL_BYTES - icon_copy_off;
            uint32_t step = rem > ICON_COPY_CHUNK ? ICON_COPY_CHUNK : rem;
            icon_copy_off += step;
            if (icon_copy_off >= ICON_TBL_BYTES) {
                icon_idx = 0u;
                stage = DOF_PATCH_Q0;
            }
        }
    } else if (stage == DOF_PATCH_Q0) {
        if (result != FX_OK) { dof_icons_active = dof_want_active; proceed_after_flags(); }
        else stage = DOF_PATCH_Q1;
    } else if (stage == DOF_PATCH_Q1) {
        if (result != FX_OK) { dof_icons_active = dof_want_active; proceed_after_flags(); }
        else stage = DOF_PATCH_Q2;
    } else if (stage == DOF_PATCH_Q2) {
        if (result != FX_OK) { dof_icons_active = dof_want_active; proceed_after_flags(); }
        else if (++icon_idx < 8u) stage = DOF_PATCH_Q0;
        else stage = DOF_CLEAN_TBL;
    } else if (stage == DOF_CLEAN_TBL) {
        if (target_icon_root != cur_icon_root) stage = DOF_SET_ROOT;
        else stage = DOF_BARRIER;
    } else if (stage == DOF_SET_ROOT) {
        stage = DOF_BARRIER;
    } else if (stage == DOF_BARRIER) {
        dof_icons_active = dof_want_active;
        start_icache_inval();
    } else if (stage == ICACHE_HEAD) {
        if (result != FX_OK || !is_dram_ptr(r->value[0])) {
            advance_icache_list();
        } else {
            icache_head = r->value[0];
            icache_node = r->value[0];
            stage = ICACHE_COUNT;
        }
    } else if (stage == ICACHE_COUNT) {
        uint32_t cnt = (result == FX_OK) ? (uint32_t)r->value[0] : 0u;
        uint32_t cap = (icache_list_idx == 0u) ? ICACHE_RING_MAX : ICACHE_HUD_MAX;
        if (cnt == 0u) {
            advance_icache_list();
        } else {
            icache_rem = cnt > cap ? cap : cnt;
            stage = ICACHE_NODE_NEXT;
        }
    } else if (stage == ICACHE_NODE_NEXT) {
        if (result != FX_OK) advance_icache_list();
        else { icache_next = r->value[0]; icache_rem--; stage = ICACHE_NODE_ELEM; }
    } else if (stage == ICACHE_NODE_ELEM) {
        if (result != FX_OK || !is_dram_ptr(r->value[0])) advance_icache_node();
        else { icache_elem = r->value[0]; stage = ICACHE_ELEM_ID; }
    } else if (stage == ICACHE_ELEM_ID) {
        if (result == FX_OK && is_dof_icon_id((uint32_t)r->value[0])) stage = ICACHE_ZAP;
        else advance_icache_node();
    } else if (stage == ICACHE_ZAP) {
        advance_icache_node();
    } else if (stage == ICACHE_BARRIER) {
        stage = HUD_READ_ELEMS;
    } else if (stage == HUD_READ_ELEMS) {
        if (result != FX_OK || !is_dram_ptr(r->value[0])) {
            proceed_after_flags();
        } else {
            hud_elems_ptr = r->value[0];
            hud_idx = 0u;
            stage = HUD_DIRTY_WIDGET;
        }
    } else if (stage == HUD_DIRTY_WIDGET) {
        if (++hud_idx < 10u) stage = HUD_DIRTY_WIDGET;
        else stage = HUD_DIRTY_PAGE;
    } else if (stage == HUD_DIRTY_PAGE) {
        stage = HUD_BARRIER;
    } else if (stage == HUD_BARRIER) {
        proceed_after_flags();
    } else if (stage == READ_DIST) {
        if (result == FX_OK && r->bytes == 8u) {
            uint32_t raw[2];
            memcpy(raw, r->data, sizeof(raw));
            dist_mm = raw[0];
            if (!status_shown || dist_mm != last_dist_mm) status_pending = 1u;
        } else {
            dist_ok = 0u;
            status_pending = 1u;
        }
        if (pos_ok) stage = READ_POS;
        else { stage = ROW; row_index = 0u; }
    } else if (stage == READ_POS) {
        if (result == FX_OK && r->bytes == 8u) {
            uint32_t fl = 0u;
            int32_t pos = 0;
            memcpy(&fl, r->data + 0u, sizeof(fl));
            memcpy(&pos, r->data + 4u, sizeof(pos));
            lens_fl = fl;
            lens_pos = pos;
            if (!lens_shown || lens_pos != last_pos || lens_fl != last_fl) lens_pending = 1u;
        } else {
            pos_ok = 0u;
            lens_pending = 1u;
        }
        stage = ROW;
        row_index = 0u;
    } else if (stage == ROW) {
        if (result != FX_OK) return result;
        revision[row_index] = (uint32_t)r->value[0];
        shown[row_index] = flags_val[row_index] + 1u;
        if (++row_index == AF_ASSIST_ROWS) rows_done();
    } else if (stage == STATUS) {
        if (result != FX_OK) return result;
        status_pending = 0u;
        status_shown = 1u;
        last_dist_mm = dist_mm;
        last_flags[0] = flags_val[0];
        last_flags[1] = flags_val[1];
        last_flags[2] = flags_val[2];
        last_flags[3] = flags_val[3];
        last_flags[4] = flags_val[4];
        last_trap_fire_cnt = trap_fire_cnt;
        stage = lens_pending ? LENS_ROW : POLL;
    } else if (stage == LENS_ROW) {
        if (result != FX_OK) return result;
        lens_pending = 0u;
        lens_shown = 1u;
        last_pos = lens_pos;
        last_fl = lens_fl;
        last_bar = synth_bar;
        last_raw_bar = raw_bar;
        stage = POLL;
    } else if (stage == POLL) {
        if (result == FX_EMPTY) {
            if (!unavailable) stage = READ_FLAGS;
            return FX_OK;
        }
        if (result != FX_OK) return result;
        if (r->bytes != sizeof(FxUiEvent)) return FX_INTEGRITY;
        FxUiEvent event;
        memcpy(&event, r->data, sizeof(event));
        if (unavailable) return FX_OK;
        if (event.event == FX_INPUT_FOCUS) {
            stage = READ_FLAGS;
            return FX_OK;
        }
        if (event.event != FX_INPUT_CHANGE || event.control < AF_ASSIST_ROW ||
            event.control >= AF_ASSIST_STATUS) {
            return FX_OK;
        }
        uint32_t i = event.control - AF_ASSIST_ROW;
        if (i == 2u && active_lens != 2u && active_lens != 3u && active_lens != 5u) {
            return FX_OK;
        }
        uint32_t max_val = (i == 4u) ? 3u : (i == 3u) ? 4u : (i == 2u) ? 3u : (i == 1u) ? 2u : 1u;
        if (event.value > max_val) {
            return FX_OK;
        }
        if (event.reserved == revision[i] && event.value != flags_val[i]) {
            pick_row = i;
            pick_value = event.value;
            stage = WRITE;
        } else {
            shown[i] = 0u;
            row_index = i;
            stage = ROW;
        }
    } else if (stage == WRITE) {
        if (refused(result)) { unavailable = 1u; start_rows(); }
        else if (result != FX_OK) return result;
        else if (r->bytes != sizeof(FxNativeCallFrame)) return FX_INTEGRITY;
        else stage = READ_FLAGS;
    } else {
        return FX_STATE;
    }
    return FX_OK;
}

static FxResult submit(const FxServiceModule *api) {
    while (stage == ROW && shown[row_index] == flags_val[row_index] + 1u) {
        if (++row_index == AF_ASSIST_ROWS) rows_done();
    }
    if (stage == CONFIGURE) return fx_sdk_lifecycle(&client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);
    if (stage == DECLARE_FLAGS) return fx_sdk_declare(&client, api, &flags_binding_info);
    if (stage == DECLARE_SET) return fx_sdk_declare(&client, api, &set_binding_info);
    if (stage == DECLARE_DIST) return fx_sdk_declare(&client, api, &dist_binding_info);
    if (stage == DECLARE_POS) return fx_sdk_declare(&client, api, &pos_binding_info);
    if (stage == OPEN_FLAGS) return fx_sdk_open(&client, api, flags_binding_info.name, 1u);
    if (stage == OPEN_SET) return fx_sdk_open(&client, api, set_binding_info.name, 1u);
    if (stage == OPEN_DIST) return fx_sdk_open(&client, api, dist_binding_info.name, 1u);
    if (stage == OPEN_POS) return fx_sdk_open(&client, api, pos_binding_info.name, 1u);
    if (stage == OPEN_MEM) return fx_sdk_open(&client, api, "core.memory", 1u);
    if (stage == OPEN_MACH) return fx_sdk_open(&client, api, "core.machine", 1u);
    if (stage == DECLARE_MEMCPY) return fx_sdk_declare(&client, api, &memcpy_binding_info);
    if (stage == OPEN_MEMCPY) return fx_sdk_open(&client, api, memcpy_binding_info.name, 1u);
    if (stage == READ_FLAGS) return fx_sdk_platform(&client, api, FX_BIND_COPY, flags_lease, 0u, 272u, 0, 0u);
    if (stage == READ_DIST) return fx_sdk_platform(&client, api, FX_BIND_COPY, dist_lease, 0u, 8u, 0, 0u);
    if (stage == READ_POS) return fx_sdk_platform(&client, api, FX_BIND_COPY, pos_lease, 0u, 8u, 0, 0u);
    if (stage == POLL) return fx_sdk_events(&client, api);

    /* DoF Style C PNG swap submissions */
    if (stage == DOF_READ_ROOT) return mach_read(api, ADDR_ICON_ROOT, 8u);
    if (stage == DOF_SAVE_Q0) {
        uint64_t ent = cur_icon_root + (uint64_t)dof_icon_map[icon_idx].id * ICON_ENTRY_BYTES;
        return mach_read(api, ent, 8u);
    }
    if (stage == DOF_SAVE_Q2) {
        uint64_t ent = cur_icon_root + (uint64_t)dof_icon_map[icon_idx].id * ICON_ENTRY_BYTES;
        return mach_read(api, ent + 16u, 8u);
    }
    if (stage == DOF_ALLOC_BUF) {
        return fx_sdk_memory_allocate(&client, api, mem_lease, ICON_BUF_ALLOC, 1u);
    }
    if (stage == DOF_WRITE_PNG) {
        const DofPngBlob *bl = &dof_png_blobs[icon_idx];
        uint8_t buf[sizeof(FxMemoryRequest) + ICON_PNG_STRIDE];
        FxMemoryRequest req = {
            .handle = icon_mem_handle,
            .bytes = bl->size,
            .offset = icon_base_off + ICON_PNG_BASE + icon_idx * ICON_PNG_STRIDE
        };
        memcpy(buf, &req, sizeof(req));
        memcpy(buf + sizeof(req), bl->data, bl->size);
        return fx_sdk_platform(&client, api, FX_BIND_CALL, mem_lease,
                               FX_MEMORY_WRITE, 0u, buf, (uint32_t)(sizeof(req) + bl->size));
    }
    if (stage == DOF_CLEAN_PNG) {
        return mach_clean(api, icon_native_buf + ICON_PNG_BASE, 5u * ICON_PNG_STRIDE);
    }
    if (stage == DOF_COPY_TBL) {
        uint32_t rem = ICON_TBL_BYTES - icon_copy_off;
        uint32_t step = rem > ICON_COPY_CHUNK ? ICON_COPY_CHUNK : rem;
        return call_memcpy(api, icon_native_buf + icon_copy_off, cur_icon_root + icon_copy_off, step);
    }
    if (stage == DOF_PATCH_Q0) {
        const DofIconMap *mp = &dof_icon_map[icon_idx];
        uint64_t ent = target_icon_root + (uint64_t)mp->id * ICON_ENTRY_BYTES;
        uint64_t q0 = dof_want_active ? ((uint64_t)dof_png_blobs[mp->blob_idx].size << 32) : saved_orig[icon_idx][0];
        return mach_write(api, ent, 8u, q0);
    }
    if (stage == DOF_PATCH_Q1) {
        const DofIconMap *mp = &dof_icon_map[icon_idx];
        uint64_t ent = target_icon_root + (uint64_t)mp->id * ICON_ENTRY_BYTES;
        return mach_write(api, ent + 8u, 8u, 0u);
    }
    if (stage == DOF_PATCH_Q2) {
        const DofIconMap *mp = &dof_icon_map[icon_idx];
        uint64_t ent = target_icon_root + (uint64_t)mp->id * ICON_ENTRY_BYTES;
        uint64_t q2 = dof_want_active
            ? (icon_native_buf + ICON_PNG_BASE + (uint64_t)mp->blob_idx * ICON_PNG_STRIDE)
            : saved_orig[icon_idx][1];
        return mach_write(api, ent + 16u, 8u, q2);
    }
    if (stage == DOF_CLEAN_TBL) {
        if (target_icon_root != cur_icon_root) {
            return mach_clean(api, target_icon_root, ICON_TBL_BYTES);
        }
        return mach_clean(api, target_icon_root + 2390u * ICON_ENTRY_BYTES, 8u * ICON_ENTRY_BYTES);
    }
    if (stage == DOF_SET_ROOT) return mach_write(api, ADDR_ICON_ROOT, 8u, target_icon_root);
    if (stage == DOF_BARRIER) return mach_barrier(api);

    /* Decoded PNG cache eviction (ring + pinned HUD) */
    if (stage == ICACHE_HEAD) {
        uint64_t mgr = (icache_list_idx == 0u) ? ADDR_ICACHE_RING : ADDR_ICACHE_HUD;
        return mach_read(api, mgr + 8u, 8u);
    }
    if (stage == ICACHE_COUNT) {
        uint64_t mgr = (icache_list_idx == 0u) ? ADDR_ICACHE_RING : ADDR_ICACHE_HUD;
        return mach_read(api, mgr + 20u, 4u);
    }
    if (stage == ICACHE_NODE_NEXT) return mach_read(api, icache_node + 8u, 8u);
    if (stage == ICACHE_NODE_ELEM) return mach_read(api, icache_node + 16u, 8u);
    if (stage == ICACHE_ELEM_ID) return mach_read(api, icache_elem, 4u);
    if (stage == ICACHE_ZAP) return mach_write(api, icache_elem, 4u, UINT32_MAX);
    if (stage == ICACHE_BARRIER) return mach_barrier(api);

    /* Mark Page 0x41 widgets 0..9 dirty for immediate redraw */
    if (stage == HUD_READ_ELEMS) return mach_read(api, ADDR_HUD_PAGE41 + 8u, 8u);
    if (stage == HUD_DIRTY_WIDGET) {
        return mach_write(api, hud_elems_ptr + (uint64_t)hud_idx * 0x50u, 1u, 1u);
    }
    if (stage == HUD_DIRTY_PAGE) return mach_write(api, ADDR_HUD_PAGE41, 1u, 1u);
    if (stage == HUD_BARRIER) return mach_barrier(api);

    if (stage == WRITE) {
        uint32_t next0 = pick_row == 0u ? pick_value : flags_val[0];
        uint32_t next1 = pick_row == 1u ? pick_value : flags_val[1];
        uint32_t next2 = pick_row == 2u ? pick_value : flags_val[2];
        uint32_t next3 = pick_row == 3u ? pick_value : flags_val[3];
        uint32_t next4 = pick_row == 4u ? pick_value : flags_val[4];
        FxNativeCallFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.abi = 1u;
        frame.bytes = sizeof(frame);
        frame.integer[0] = next0;
        frame.integer[1] = next1;
        frame.integer[2] = next2;
        frame.integer[3] = next3;
        frame.integer[4] = next4;
        return fx_sdk_call_frame(&client, api, set_lease, &frame);
    }
    FxUiControl c = {
        .abi = 1u, .bytes = sizeof(c),
        .id = stage == PAGE ? AF_ASSIST_PAGE
            : stage == ROW ? AF_ASSIST_ROW + row_index
            : stage == STATUS ? AF_ASSIST_STATUS
            : AF_ASSIST_LENS,
        .parent = stage == PAGE ? 0u : AF_ASSIST_PAGE,
        .flags = FX_UI_VISIBLE
    };
    if (stage == PAGE) {
        c.kind = FX_UI_PAGE;
        c.flags |= FX_UI_ENABLED;
        text(c.label, "AF Peak & Dist");
    } else if (stage == ROW) {
        c.kind = FX_UI_CHOICE;
        c.value = flags_val[row_index];
        if (row_index == 2u) {
            if (!unavailable && (active_lens == 2u || active_lens == 3u || active_lens == 5u)) c.flags |= FX_UI_ENABLED;
            c.option_count = 4u;
            text(c.options[0], "OFF");
            if (active_lens == 2u) {
                text(c.label, "60mm Limiter");
                text(c.options[1], "0.5m-Inf");
                text(c.options[2], "0.3-1.0m");
                text(c.options[3], "MFD-0.28");
            } else if (active_lens == 3u) {
                text(c.label, "8-15 UW Lim");
                text(c.options[1], "Hyp-Near");
                text(c.options[2], "Hyp Band");
                text(c.options[3], "Dome Inf");
            } else if (active_lens == 4u) {
                text(c.label, "8-15+1.4 Cal");
                text(c.options[1], "Hyp-Near");
                text(c.options[2], "Hyp Band");
                text(c.options[3], "Dome Inf");
            } else if (active_lens == 5u) {
                text(c.label, "Z50MC Lim");
                text(c.options[1], "0.16-0.25");
                text(c.options[2], "0.20-0.50");
                text(c.options[3], "0.30-Inf");
            } else {
                text(c.label, "Focus Limiter");
                text(c.options[1], "---");
                text(c.options[2], "---");
                text(c.options[3], "---");
            }
        } else if (row_index == 3u) {
            if (!unavailable) c.flags |= FX_UI_ENABLED;
            text(c.label, row_labels[row_index]);
            c.option_count = 5u;
            text(c.options[0], "Air");
            text(c.options[1], "Flat");
            text(c.options[2], "HS140");
            text(c.options[3], "NA140");
            text(c.options[4], "D230");
        } else if (row_index == 4u) {
            if (!unavailable) c.flags |= FX_UI_ENABLED;
            text(c.label, row_labels[row_index]);
            c.option_count = 4u;
            text(c.options[0], "OFF");
            text(c.options[1], "Ultra");
            text(c.options[2], "Strict");
            text(c.options[3], "Wide");
        } else if (row_index == 1u) {
            if (!unavailable) c.flags |= FX_UI_ENABLED;
            text(c.label, row_labels[row_index]);
            c.option_count = 3u;
            text(c.options[0], "OFF");
            text(c.options[1], "Dist");
            text(c.options[2], "DoF");
        } else {
            if (!unavailable) c.flags |= FX_UI_ENABLED;
            text(c.label, row_labels[row_index]);
            c.option_count = 2u;
            text(c.options[0], "OFF");
            text(c.options[1], "ON");
        }
    } else if (stage == STATUS) {
        c.kind = FX_UI_ACTION;
        text(c.label, "Status");
        status_text(c.text);
    } else {
        c.kind = FX_UI_ACTION;
        text(c.label, "Lens");
        lens_text(c.text);
    }
    return fx_sdk_ui(&client, api, &c);
}

int fenestra_module_entry(const FxModuleServices *base) {
    if (!base || base->bytes != sizeof(FxServiceModule)) return 1;
    const FxServiceModule *api = (const FxServiceModule *)base;
    if (api->service_abi != FX_SERVICE_ABI) return 2;
    if (client.pending) {
        FxServiceReply reply;
        FxResult taken = fx_sdk_take(&client, api, &reply);
        if (taken == FX_BUSY) return 0;
        if (taken != FX_OK) return 3;
        FxResult handled = take(&reply);
        if (handled != FX_OK) return 4;
    }
    FxResult sent = submit(api);
    return sent == FX_OK || sent == FX_BUSY ? 0 : 5;
}
