/* SPDX-License-Identifier: GPL-3.0-only */
/* Z8 C:3.11 Strict Focus Confirm native capsule pack (Fenestra WLM v4).
 * Zero motor writes (Gate 6G-3); runtime-switchable Off / True Green / 45MP Strict. */
#include "fenestra_native_pack.h"
#include "fenestra_native_locale.h"

#ifdef SAF_FXLOG
#include "fenestra_fxlog.h"

FXLOG_DEFINE("strict_af", 15, 64, 4, SAF_BUILD_ID, 2);

enum {
    BEAT_VOTE_WIN = 0,
    BEAT_JUMP_RESET,
    BEAT_DEFOCUS_GATE,
    BEAT_SET_MODE,
};
#endif

#define OPEN            UINT32_C(0x80000000)
#define COUNT_MASK      (OPEN - 1u)
#define SAF_MAGIC       UINT32_C(0x31464153) /* "SAF1" */

/* Verified Z8 C:3.11 RAM globals (live-verified on Z8 C 3.11-UW). */
#define SUBJ_RECT_ADDR  UINT64_C(0x0A03BB7850) /* u16[4]: x0, y0, x1, y1 */
#define FP_RECT_ADDR    UINT64_C(0x0A03BB75C0) /* u16[4]: x0, y0, x1, y1 */
#define AF_THR_ADDR     UINT64_C(0x0A037DBCDC) /* s32: computed PDAF tolerance (Q8 um) */
#define AF_DEFOCUS_OFF  UINT32_C(0x0008B190)   /* s32: PDAF defocus (Q8 um) off x19 */

#define JUMP_THRESH_PX   UINT32_C(600)
#define DEF_HOLD_CAP     UINT32_C(3)
#define DEF_STRICT_SCALE UINT32_C(64)          /* 64 / 128 = 0.50x */

#define S32_MAX_VAL     INT32_C(0x7FFFFFFF)
#define S32_MIN_VAL     (-INT32_C(0x7FFFFFFF) - 1)

enum {
    SAF_MODE_OFF         = 0u,
    SAF_MODE_TRUE_GREEN  = 1u,
    SAF_MODE_45MP_STRICT = 2u,
};

/* Shared state pinned at 0x40BC3000 for frontend FX_BIND_TABLE reads (128 bytes). */
typedef struct {
    uint32_t magic;            /* +0x00: SAF_MAGIC ("SAF1") */
    uint32_t mode;             /* +0x04: configured mode (0=Off, 1=True Green, 2=45MP Strict) */
    uint32_t active_mode;      /* +0x08: effective mode (0 while pack stopped/unpublished) */
    uint32_t hold_cap;         /* +0x0C: AF-C green hold window cap in frames (1..15, def 3) */
    uint32_t cdaf_cleared;     /* +0x10: Hook 3 (AF-S CDAF fail green cleared) */
    uint32_t grade3_gated;     /* +0x14: Hook 6 (Grade-3 a1 bypass blocked) */
    uint32_t win_capped;       /* +0x18: Hook 4 (AF-C hold window capped) */
    uint32_t jump_resets;      /* +0x1C: Hook 4 (1-frame box-jump latch resets) */
    uint32_t defocus_gated;    /* +0x20: Hook 7 (45MP Strict defocus denials) */
    uint32_t strict_scale;     /* +0x24: fixed-point /128 scale (def 64 = 0.50x) */
    int32_t  last_defocus;     /* +0x28: last observed PDAF defocus (Q8 um) */
    int32_t  last_thr;         /* +0x2C: last observed PDAF tolerance (Q8 um) */
    uint32_t prev_cx;          /* +0x30: previous active box center X */
    uint32_t prev_cy;          /* +0x34: previous active box center Y */
    uint32_t prev_valid;       /* +0x38: 1 once prev_cx/cy initialized */
    uint32_t defocus_passed;   /* +0x3C: Hook 7 (45MP Strict AF-C green passed) */
    uint32_t pad[16];          /* +0x40..+0x7F (total 128 bytes) */
} SafSharedState;

_Static_assert(sizeof(SafSharedState) == 128u, "SafSharedState must be 128 bytes");

__attribute__((section(".saf.state"), used))
SafSharedState saf_state = {
    .magic        = SAF_MAGIC,
    .mode         = SAF_MODE_TRUE_GREEN,
    .active_mode  = SAF_MODE_OFF,
    .hold_cap     = DEF_HOLD_CAP,
    .strict_scale = DEF_STRICT_SCALE,
    .last_defocus = S32_MAX_VAL,
    .last_thr     = 0,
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
            __atomic_store_n(&saf_state.active_mode,
                             __atomic_load_n(&saf_state.mode, __ATOMIC_ACQUIRE),
                             __ATOMIC_RELEASE);
#ifdef SAF_FXLOG
            FXLOG_I("strict_af publish/resume mode=%u", saf_state.mode);
#endif
            return FX_OK;
        case FX_NATIVE_PACK_STOP:
        case FX_NATIVE_PACK_FAULT:
        case FX_NATIVE_PACK_ABORT:
            __atomic_store_n(&saf_state.active_mode, SAF_MODE_OFF, __ATOMIC_RELEASE);
            atomic_fetch_and_explicit(&gate, COUNT_MASK, memory_order_acq_rel);
            if (pending(context)) return FX_BUSY;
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
        .pending = pending,
        .event = event,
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

/* Callable from Fenestra WASM frontend via FX_BIND_FUNCTION at 0x40BC0100. */
__attribute__((section(".text.set_mode"), used))
uint64_t saf_set_mode(uint64_t new_mode) {
    uint32_t m = (uint32_t)new_mode;
    if (m > SAF_MODE_45MP_STRICT) {
        return (uint64_t)__atomic_load_n(&saf_state.mode, __ATOMIC_ACQUIRE);
    }
    __atomic_store_n(&saf_state.mode, m, __ATOMIC_RELEASE);
    __atomic_store_n(&saf_state.prev_valid, 0u, __ATOMIC_RELEASE);
    if (atomic_load_explicit(&gate, memory_order_acquire) & OPEN) {
        __atomic_store_n(&saf_state.active_mode, m, __ATOMIC_RELEASE);
    }
#ifdef SAF_FXLOG
    fxlog_beat(BEAT_SET_MODE, m);
    FXLOG_I("strict_af set_mode=%u", m);
#endif
    return (uint64_t)m;
}

/* Hook 4 C handler: AF-C hold window cap + 1-frame box-jump latch reset. */
uint32_t fx_saf_vote_win(uint32_t win, uint32_t prev_pub,
                         volatile uint16_t *cnt_in, volatile uint16_t *cnt_out) {
    if (!enter()) return win;
#ifdef SAF_FXLOG
    fxlog_beat(BEAT_VOTE_WIN, prev_pub);
#endif

    const volatile uint16_t *subj = (const volatile uint16_t *)SUBJ_RECT_ADDR;
    uint32_t x0 = subj[0], y0 = subj[1], x1 = subj[2], y1 = subj[3];
    if ((x0 | y0 | x1 | y1) == 0u) {
        const volatile uint16_t *fp = (const volatile uint16_t *)FP_RECT_ADDR;
        x0 = fp[0]; y0 = fp[1]; x1 = fp[2]; y1 = fp[3];
    }

    uint32_t jumped = 0u;
    if ((x0 | y0 | x1 | y1) != 0u) {
        uint32_t cx = (x0 + x1) >> 1;
        uint32_t cy = (y0 + y1) >> 1;
        if (saf_state.prev_valid) {
            uint32_t dx = cx > saf_state.prev_cx ? (cx - saf_state.prev_cx) : (saf_state.prev_cx - cx);
            uint32_t dy = cy > saf_state.prev_cy ? (cy - saf_state.prev_cy) : (saf_state.prev_cy - cy);
            if ((dx + dy) > JUMP_THRESH_PX) {
                jumped = 1u;
            }
        }
        saf_state.prev_cx = cx;
        saf_state.prev_cy = cy;
        saf_state.prev_valid = 1u;
    }

    if (prev_pub == 2u) {
        if (jumped) {
            *cnt_in = 0u;
            *cnt_out = 0u;
            win = 1u;
            saf_state.jump_resets++;
#ifdef SAF_FXLOG
            fxlog_beat(BEAT_JUMP_RESET, 1u);
#endif
        } else {
            uint32_t cap = saf_state.hold_cap;
            if (cap < 1u) cap = 1u;
            if (cap > 15u) cap = 15u;
            if (win > cap) {
                win = cap;
                saf_state.win_capped++;
            }
            if (win == 0u) win = 1u;
        }
    }

    leave();
    return win;
}

/* Hook 7 C handler: 45MP Strict display-only AF-C residual defocus gate. */
uint32_t fx_saf_defocus_gate(uint32_t af_res, uint32_t af_mode, const uint8_t *af_ctx) {
    if (!enter()) return af_res;
    if (af_res == 2u && af_mode == 2u && af_ctx != (const uint8_t *)0) {
        int32_t defocus = *(const volatile int32_t *)(af_ctx + AF_DEFOCUS_OFF);
        int32_t thr = *(const volatile int32_t *)AF_THR_ADDR;
        saf_state.last_defocus = defocus;
        saf_state.last_thr = thr;

        if (defocus != S32_MAX_VAL && defocus != S32_MIN_VAL && thr > 0) {
            uint64_t abs_def = (defocus < 0)
                ? (uint64_t)(-(int64_t)defocus)
                : (uint64_t)(uint32_t)defocus;
            uint32_t scale = saf_state.strict_scale;
            if (scale == 0u || scale > 128u) scale = DEF_STRICT_SCALE;
            uint64_t strict_thr = ((uint64_t)(uint32_t)thr * (uint64_t)scale) >> 7;
            if (abs_def > strict_thr) {
                af_res = 0u;
                saf_state.defocus_gated++;
#ifdef SAF_FXLOG
                fxlog_beat(BEAT_DEFOCUS_GATE, 1u);
#endif
            } else {
                saf_state.defocus_passed++;
            }
        }
    }
    leave();
    return af_res;
}