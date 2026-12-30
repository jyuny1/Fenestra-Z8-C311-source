/* SPDX-License-Identifier: GPL-3.0-only */
/* Z8 C:3.11 Shadow Gap Fix (Sub-Black Level Fix) native capsule pack.
 * Ported to Fenestra WLM v4 with 3 active modes + OFF, live telemetry, and fxlog. */
#include "fenestra_native_pack.h"
#include "fenestra_native_locale.h"

#ifdef SGF_FXLOG
#include "fenestra_fxlog.h"

FXLOG_DEFINE("shadow_gap_fix", 14, 64, 6, SGF_BUILD_ID, 3);

enum {
    BEAT_PPC_GAIN = 0,
    BEAT_CRA_WRITE,
    BEAT_CALIB_TABLE,
    BEAT_WB_A,
    BEAT_WB_B,
    BEAT_HW_BYPASS,
};
#endif

#define OPEN            UINT32_C(0x80000000)
#define COUNT_MASK      (OPEN - 1u)
#define SGF_MAGIC       UINT32_C(0x31464753) /* "SGF1" */

/* Verified Z8 C:3.11 RAM globals (live-tested on Z8 C 3.11-UW).
 * PIPE_MODE_ADDR: 0 = Photo S/CL/CH, 1 = Movie, 2 = Photo HSFC (C15/C30/C60/C120). */
#define STILL_PPC_CTX   UINT64_C(0x0a0496f278)
#define LV_PPC_CTX      UINT64_C(0x0a029bdce8)
#define PIPE_MODE_ADDR  UINT64_C(0x0a03bd0628)
#define CRA_BUF_ADDR    UINT64_C(0x0a049713c0)
#define CRA_DST_ADDR    UINT64_C(0x0a0496fd80)

#define GAIN_UNITY      UINT32_C(0x1000)
#define GAIN_THRESH     UINT32_C(0x1010)
#define CRA_PACK_UNITY  UINT32_C(0x10001000)

enum {
    SGF_MODE_OFF      = 0u,
    SGF_MODE_UNITY    = 1u,
    SGF_MODE_EQUALIZE = 2u,
    SGF_MODE_BYPASS   = 3u,
};

/* Shared state pinned at 0x40BB3000 for frontend FX_BIND_TABLE reads (128 bytes). */
typedef struct {
    uint32_t magic;            /* +0x00: SGF_MAGIC ("SGF1") */
    uint32_t mode;             /* +0x04: 0=OFF, 1=Unity, 2=Equalize WB, 3=HW Bypass */
    uint32_t wb_comp_active;   /* +0x08: 1 when Hook 1 modified still_ppc_ctx */
    uint32_t reserved0;        /* +0x0C */
    uint32_t saved_gain[4];    /* +0x10: orig R, Gr, Gb, B from cra_buf */
    uint32_t saved_cra_10_lo;  /* +0x20: orig cra_buf[4] */
    uint32_t saved_cra_10_hi;  /* +0x24: orig cra_buf[5] */
    uint32_t hook1_applied;    /* +0x28 */
    uint32_t hook1_skipped;    /* +0x2C */
    uint32_t hook2_applied;    /* +0x30 */
    uint32_t hook2_skipped;    /* +0x34 */
    uint32_t hook3_applied;    /* +0x38 */
    uint32_t hook4_applied;    /* +0x3C */
    uint32_t hook5_applied;    /* +0x40 */
    uint32_t hook6_applied;    /* +0x44 */
    uint32_t last_ppc_ctx_lo;  /* +0x48 */
    uint32_t last_ppc_ctx_hi;  /* +0x4C */
    uint32_t last_pipe_mode;   /* +0x50 */
    uint32_t hsfc_eq_applied;  /* +0x54 */
    uint32_t pad[10];          /* +0x58..+0x7F (total 128 bytes) */
} SgfSharedState;

_Static_assert(sizeof(SgfSharedState) == 128u, "SgfSharedState must be 128 bytes");

__attribute__((section(".sgf.state"), used))
SgfSharedState sgf_state = {
    .magic = SGF_MAGIC,
    .mode = SGF_MODE_BYPASS,
};

static _Atomic uint32_t gate;

static const FxNativeLocale stock_locale = {
    FX_NATIVE_LOCALE_ABI, sizeof(FxNativeLocale), 36u,
    3136u, UINT64_C(0x4327c5a0), UINT64_C(0x439daf58)
};
static const FxNativePackSymbol locale_export = {
    FX_NATIVE_LOCALE_SYMBOL, 1u, FX_NATIVE_PACK_SYMBOL_DATA, (uintptr_t)&stock_locale
};

static int enter(void) {
    uint32_t state = atomic_load_explicit(&gate, memory_order_relaxed);
    while (state & OPEN) {
        if (atomic_compare_exchange_weak_explicit(&gate, &state, state + 1u,
                memory_order_acquire, memory_order_relaxed)) {
            return 1;
        }
    }
    return 0;
}

static void leave(void) {
    atomic_fetch_sub_explicit(&gate, 1u, memory_order_release);
}

static uint32_t pending(void *context) {
    (void)context;
    return atomic_load_explicit(&gate, memory_order_acquire) & COUNT_MASK;
}

static FxResult event(void *context, uint32_t op) {
    switch (op) {
        case FX_NATIVE_PACK_GUI_POLL:
            return FX_OK;
        case FX_NATIVE_PACK_PUBLISH:
        case FX_NATIVE_PACK_RESUME:
            if (pending(context)) return FX_BUSY;
            atomic_store_explicit(&gate, OPEN, memory_order_release);
#ifdef SGF_FXLOG
            FXLOG_I("pack publish/resume mode=%u", sgf_state.mode);
#endif
            return FX_OK;
        case FX_NATIVE_PACK_STOP:
        case FX_NATIVE_PACK_FAULT:
        case FX_NATIVE_PACK_ABORT:
            atomic_fetch_and_explicit(&gate, COUNT_MASK, memory_order_acq_rel);
            if (pending(context)) return FX_BUSY;
            __atomic_store_n(&sgf_state.wb_comp_active, 0u, __ATOMIC_RELEASE);
            return FX_OK;
        default:
            return FX_ARGUMENT;
    }
}

__attribute__((section(".text.entry")))
FxResult fx_native_pack_entry(const FxNativePackHost *host, FxNativePackExports *out) {
    if (!host || !out || host->abi != FX_NATIVE_PACK_ABI ||
        host->bytes < sizeof(*host) || !host->lookup) {
        return FX_ARGUMENT;
    }
    *out = (FxNativePackExports){
        .abi = FX_NATIVE_PACK_ABI,
        .bytes = sizeof(*out),
        .context = &gate,
        .event = event,
        .pending = pending,
    };
    uintptr_t locale = 0u;
    FxResult found = host->lookup(host->context, FX_NATIVE_LOCALE_SYMBOL, 1u, &locale);
    if (found == FX_CAPABILITY) {
        out->symbols = &locale_export;
        out->symbol_count = 1u;
    } else if (found != FX_OK || !locale) {
        return FX_INTEGRITY;
    }
    return FX_OK;
}

/* Frontend control binding pinned at 0x40BB0100 (FX_CALL_AAPCS64). */
__attribute__((section(".text.set_mode"), used))
uint64_t sgf_set_mode(uint64_t new_mode) {
    if (new_mode > SGF_MODE_BYPASS) return 1u;
    uint32_t m = (uint32_t)new_mode;
    __atomic_store_n(&sgf_state.mode, m, __ATOMIC_RELEASE);
    if (m == SGF_MODE_OFF) {
        __atomic_store_n(&sgf_state.wb_comp_active, 0u, __ATOMIC_RELEASE);
    }
    __asm__ volatile("dsb sy" ::: "memory");
#ifdef SGF_FXLOG
    FXLOG_I("set_mode=%u", m);
#endif
    return 0u;
}

/* Hook 1: PPC pre-gain write @ 0x4116ed24 (after stock `stp d1, d0, [x8]`). */
void fx_sgf_hook_ppc_gain(uintptr_t ppc_ctx, volatile uint32_t *cra_buf) {
    if (!cra_buf || !enter()) return;

    uint32_t mode = __atomic_load_n(&sgf_state.mode, __ATOMIC_ACQUIRE);
    sgf_state.last_ppc_ctx_lo = (uint32_t)ppc_ctx;
    sgf_state.last_ppc_ctx_hi = (uint32_t)(ppc_ctx >> 32);

    if (ppc_ctx == STILL_PPC_CTX) {
        if (mode < SGF_MODE_UNITY || mode > SGF_MODE_BYPASS) {
            __atomic_store_n(&sgf_state.wb_comp_active, 0u, __ATOMIC_RELEASE);
            sgf_state.hook1_skipped++;
#ifdef SGF_FXLOG
            fxlog_beat(BEAT_PPC_GAIN, 1u);
#endif
            leave();
            return;
        }

        uint32_t orig_r  = cra_buf[0];
        uint32_t orig_gr = cra_buf[1];
        uint32_t orig_gb = cra_buf[2];
        uint32_t orig_b  = cra_buf[3];
        sgf_state.saved_gain[0] = orig_r;
        sgf_state.saved_gain[1] = orig_gr;
        sgf_state.saved_gain[2] = orig_gb;
        sgf_state.saved_gain[3] = orig_b;

        uint32_t gr_ctx = *(const volatile uint32_t *)(ppc_ctx + 0x14cu);
        uint32_t g = (gr_ctx <= GAIN_THRESH) ? GAIN_UNITY : orig_gr;

        cra_buf[0] = g;
        cra_buf[1] = g;
        cra_buf[2] = g;
        cra_buf[3] = g;
        cra_buf[4] = CRA_PACK_UNITY;
        cra_buf[5] = CRA_PACK_UNITY;

        __atomic_store_n(&sgf_state.wb_comp_active, 1u, __ATOMIC_RELEASE);
        sgf_state.hook1_applied++;
#ifdef SGF_FXLOG
        fxlog_beat(BEAT_PPC_GAIN, 2u);
        FXLOG_I("H1 still mode=%u g=%x origR=%x", mode, g, orig_r);
#endif
        leave();
        return;
    }

    if (ppc_ctx == LV_PPC_CTX) {
        uint32_t pipe_mode = *(const volatile uint32_t *)(uintptr_t)PIPE_MODE_ADDR;
        sgf_state.last_pipe_mode = pipe_mode;
        if (pipe_mode != 0u) {
            /* Clear stale STILL_PPC_CTX WB compensation when entering HSFC (C15/C30/C60/C120)
             * or Movie. Do not clear when pipe_mode == 0 (normal Photo EVF/LV) because LV can
             * resume while a just-captured S/CL/CH still is still finishing Hooks 3/4/5. */
            __atomic_store_n(&sgf_state.wb_comp_active, 0u, __ATOMIC_RELEASE);
        }
        if (mode == SGF_MODE_EQUALIZE || mode == SGF_MODE_BYPASS) {
            uint32_t idx = *(const volatile uint32_t *)ppc_ctx;
            if ((uint32_t)(idx - 1u) < 0x14u && pipe_mode == 2u) {
                uint32_t gr_ctx = *(const volatile uint32_t *)(ppc_ctx + 0x14cu);
                if (gr_ctx <= GAIN_THRESH) {
                    uint32_t r  = cra_buf[0];
                    uint32_t gr = cra_buf[1];
                    uint32_t gb = cra_buf[2];
                    uint32_t b  = cra_buf[3];
                    if (gr >= GAIN_UNITY && gr <= GAIN_THRESH &&
                        gb >= GAIN_UNITY && gb <= GAIN_THRESH) {
                        uint32_t nr = (uint32_t)((((uint64_t)r << 12) + (gr >> 1)) / gr);
                        uint32_t nb = (uint32_t)((((uint64_t)b << 12) + (gb >> 1)) / gb);
                        if ((uint32_t)(nr - (GAIN_UNITY + 1u)) < 4u) nr = GAIN_UNITY;
                        if ((uint32_t)(nb - (GAIN_UNITY + 1u)) < 4u) nb = GAIN_UNITY;
                        cra_buf[0] = nr;
                        cra_buf[1] = GAIN_UNITY;
                        cra_buf[2] = GAIN_UNITY;
                        cra_buf[3] = nb;
                        sgf_state.hook1_applied++;
                        sgf_state.hsfc_eq_applied++;
#ifdef SGF_FXLOG
                        fxlog_beat(BEAT_PPC_GAIN, 3u);
                        if (sgf_state.hsfc_eq_applied <= 4u) {
                            FXLOG_I("H1 hsfc eq nr=%x nb=%x idx=%u", nr, nb, idx);
                        }
#endif
                        leave();
                        return;
                    }
                }
            }
        }
    }

    sgf_state.hook1_skipped++;
#ifdef SGF_FXLOG
    fxlog_beat(BEAT_PPC_GAIN, 1u);
#endif
    leave();
}

/* Hook 2: CRA write / early-return @ 0x4116ed54.
 * Returns 1 to skip stock body and return 0; returns 0 to run stock. */
uint32_t fx_sgf_hook_cra_write(uintptr_t ppc_ctx) {
    if (!enter()) return 0u;

    uint32_t mode = __atomic_load_n(&sgf_state.mode, __ATOMIC_ACQUIRE);
    int apply = 0;

    if (ppc_ctx == STILL_PPC_CTX) {
        if (mode >= SGF_MODE_UNITY && mode <= SGF_MODE_BYPASS) {
            apply = 1;
        }
    } else if (ppc_ctx == LV_PPC_CTX && (mode == SGF_MODE_EQUALIZE || mode == SGF_MODE_BYPASS)) {
        uint32_t idx = *(const volatile uint32_t *)ppc_ctx;
        uint32_t pipe_mode = *(const volatile uint32_t *)(uintptr_t)PIPE_MODE_ADDR;
        if ((uint32_t)(idx - 1u) < 0x14u && pipe_mode == 2u) {
            apply = 1;
        }
    }

    if (apply) {
        volatile uint32_t *cra_buf = (volatile uint32_t *)(uintptr_t)CRA_BUF_ADDR;
        volatile uint64_t *cra_dst_ptr = (volatile uint64_t *)(uintptr_t)(CRA_DST_ADDR + 0x70u);
        sgf_state.saved_cra_10_lo = cra_buf[4];
        sgf_state.saved_cra_10_hi = cra_buf[5];
        cra_buf[4] = CRA_PACK_UNITY;
        cra_buf[5] = CRA_PACK_UNITY;
        *cra_dst_ptr = CRA_BUF_ADDR;
        sgf_state.hook2_applied++;
#ifdef SGF_FXLOG
        fxlog_beat(BEAT_CRA_WRITE, 2u);
#endif
        leave();
        return 1u;
    }

    sgf_state.hook2_skipped++;
#ifdef SGF_FXLOG
    fxlog_beat(BEAT_CRA_WRITE, 1u);
#endif
    leave();
    return 0u;
}

/* Hook 3: Calibration table RB compensation @ 0x4113da10 (after bl 0x4113d444). */
void fx_sgf_hook_calib_table(uint8_t *calib) {
    if (!calib || !enter()) return;

    uint32_t pipe_mode = *(const volatile uint32_t *)(uintptr_t)PIPE_MODE_ADDR;
    if (pipe_mode != 0u || !__atomic_load_n(&sgf_state.wb_comp_active, __ATOMIC_ACQUIRE)) {
        leave();
        return;
    }

    uint32_t r  = sgf_state.saved_gain[0];
    uint32_t gr = sgf_state.saved_gain[1];
    uint32_t gb = sgf_state.saved_gain[2];
    uint32_t b  = sgf_state.saved_gain[3];
    if (!r || !gr || !gb || !b || (r == gr && b == gb)) {
        leave();
        return;
    }

    uint64_t scale_r = (((uint64_t)r << 16) + (gr >> 1)) / gr;
    uint64_t scale_b = (((uint64_t)b << 16) + (gb >> 1)) / gb;

    /* Table 1: 14-bit entries (clamped to 0x3fff), max 600. */
    uint32_t cnt1 = (uint32_t)calib[0x22au] * (uint32_t)calib[0x22bu];
    if (cnt1 > 600u) cnt1 = 600u;
    if (cnt1) {
        volatile uint16_t *r14 = (volatile uint16_t *)(calib + 0x0f2eu);
        volatile uint16_t *b14 = (volatile uint16_t *)(calib + 0x188eu);
        for (uint32_t i = 0; i < cnt1; ++i) {
            uint64_t vr = ((uint64_t)r14[i] * scale_r + 0x8000u) >> 16;
            if (vr > 0x3fffu) vr = 0x3fffu;
            r14[i] = (uint16_t)vr;

            uint64_t vb = ((uint64_t)b14[i] * scale_b + 0x8000u) >> 16;
            if (vb > 0x3fffu) vb = 0x3fffu;
            b14[i] = (uint16_t)vb;
        }
    }

    /* Table 2: 12-bit entries (clamped to 0xfff) + shifted 14-bit mirror, max 3600. */
    uint32_t cnt2 = (uint32_t)(*(const volatile uint16_t *)(calib + 0x478u)) *
                    (uint32_t)(*(const volatile uint16_t *)(calib + 0x47au));
    if (cnt2 > 3600u) cnt2 = 3600u;
    if (cnt2) {
        volatile uint16_t *r12 = (volatile uint16_t *)(calib + 0x2b4eu);
        volatile uint16_t *b12 = (volatile uint16_t *)(calib + 0x638eu);
        volatile uint16_t *r14 = (volatile uint16_t *)(calib + 0x7faeu);
        volatile uint16_t *b14 = (volatile uint16_t *)(calib + 0xb7eeu);
        for (uint32_t i = 0; i < cnt2; ++i) {
            uint64_t vr = ((uint64_t)r12[i] * scale_r + 0x8000u) >> 16;
            if (vr > 0x0fffu) vr = 0x0fffu;
            r12[i] = (uint16_t)vr;
            r14[i] = (uint16_t)(vr << 2);

            uint64_t vb = ((uint64_t)b12[i] * scale_b + 0x8000u) >> 16;
            if (vb > 0x0fffu) vb = 0x0fffu;
            b12[i] = (uint16_t)vb;
            b14[i] = (uint16_t)(vb << 2);
        }
    }

    sgf_state.hook3_applied++;
#ifdef SGF_FXLOG
    fxlog_beat(BEAT_CALIB_TABLE, 2u);
    FXLOG_I("H3 calib cnt1=%u cnt2=%u sr=%x", cnt1, cnt2, (uint32_t)scale_r);
#endif
    leave();
}

/* Hooks 4 & 5: EXIF / MakerNote WB RB coefficient compensation @ 0x40ea7a30 / 0x40ea7ae0. */
void fx_sgf_hook_wb(uint8_t *exif_ctx, uint32_t path_id) {
    if (!exif_ctx || !enter()) return;

    uint32_t pipe_mode = *(const volatile uint32_t *)(uintptr_t)PIPE_MODE_ADDR;
    if (pipe_mode != 0u || !__atomic_load_n(&sgf_state.wb_comp_active, __ATOMIC_ACQUIRE)) {
        leave();
        return;
    }

    uint32_t r  = sgf_state.saved_gain[0];
    uint32_t gr = sgf_state.saved_gain[1];
    uint32_t gb = sgf_state.saved_gain[2];
    uint32_t b  = sgf_state.saved_gain[3];
    if (!r || !gr || !gb || !b) {
        leave();
        return;
    }

    volatile uint16_t *wb_rb = (volatile uint16_t *)(exif_ctx + 0x5708u);
    uint64_t wr = ((uint64_t)wb_rb[0] * r + (gr >> 1)) / gr;
    if (wr > 0xffffu) wr = 0xffffu;
    wb_rb[0] = (uint16_t)wr;

    uint64_t wb = ((uint64_t)wb_rb[1] * b + (gb >> 1)) / gb;
    if (wb > 0xffffu) wb = 0xffffu;
    wb_rb[1] = (uint16_t)wb;

    if (path_id == 0u) {
        sgf_state.hook4_applied++;
#ifdef SGF_FXLOG
        fxlog_beat(BEAT_WB_A, 2u);
        FXLOG_I("H4 wbA R=%u B=%u", (uint32_t)wr, (uint32_t)wb);
#endif
    } else {
        sgf_state.hook5_applied++;
#ifdef SGF_FXLOG
        fxlog_beat(BEAT_WB_B, 2u);
        FXLOG_I("H5 wbB R=%u B=%u", (uint32_t)wr, (uint32_t)wb);
#endif
    }
    leave();
}

/* Hook 6: Sensor digital pre-gain HW bypass (Mode 3 only) @ 0x4116d0f0. */
void fx_sgf_hook_hw_bypass(uintptr_t ppc_ctx, volatile uint8_t *hw_blk) {
    if (!hw_blk || !enter()) return;

    uint32_t mode = __atomic_load_n(&sgf_state.mode, __ATOMIC_ACQUIRE);
    if (mode == SGF_MODE_BYPASS && ppc_ctx == STILL_PPC_CTX) {
        uint32_t gr_ctx = *(const volatile uint32_t *)(ppc_ctx + 0x14cu);
        if (gr_ctx <= GAIN_THRESH) {
            hw_blk[2] = 0u;
            sgf_state.hook6_applied++;
#ifdef SGF_FXLOG
            fxlog_beat(BEAT_HW_BYPASS, 2u);
            FXLOG_I("H6 hw_bypass gr_ctx=%x", gr_ctx);
#endif
        }
    }
    leave();
}