/* SPDX-License-Identifier: GPL-3.0-only */
/* af_assist native component for Nikon Z8 C3.11 (slot 0x409C0000).
 *
 * Runtime state at 0x409C1000 (WRITE page):
 *   +0x00: uint32_t marker      (0x41464153 = "AFAS")
 *   +0x04: uint32_t af_peaking  (0 = stock MF/M-A only, 1 = allow in AF modes)
 *   +0x08: uint32_t keep_dist   (0 = stock, 1 = keep focus distance OSD on)
 *   +0x20: uint32_t limit_zone  (0 = OFF, 1..3 = lens-specific limiter zone)
 *   +0x24: uint32_t active_lens_id (0 = other, 2 = 60mm, 3 = 8-15mm, 4 = 8-15+1.4x, 5 = Z MC 50mm)
 *   +0x28: uint64_t cal_word    (profiled FTZ lenses; atomic)
 *            [31:0]  int32_t  pos_offset  (P_canon = POS - pos_offset)
 *            [63:32] uint32_t cal_state   (0 = UNCALIBRATED,
 *                                          2 = 60mm EXACT_ENDSTOP,
 *                                          3 = 8-15mm EXACT_ENDSTOP)
 *          60mm:   Inf = -2409, MFD = +5015, SPAN = 7424 (dual-endstop).
 *          8-15mm: Inf =     0, MFD = +3165, SPAN = 3165 (far-endstop only).
 *   +0x30: uint64_t last_osd_cntpct (CNTPCT_EL0 at last af_assist_hook_bar, 24 MHz)
 *   +0x38: uint32_t last_osd_pos    (POS at previous af_assist_hook_bar)
 *   +0x3c: uint32_t osd_pos_stable  (0 = unseeded, 1 = one frame seen,
 *                                    2 = stable: 2+ identical consecutive frames)
 */

    .section .text.af_assist_init, "ax", %progbits
    .balign 4
    .global af_assist_init
    .type af_assist_init, %function
af_assist_init:
    cbz     x0, .Larg_err
    cbz     x1, .Larg_err
    ldr     w9, [x0]                     /* host->abi */
    ldr     w11, [x0, #4]                /* host->bytes */
    mov     w10, #40                     /* sizeof(FxNativePackHost) */
    cmp     w9, #1                       /* FX_NATIVE_PACK_ABI */
    ccmp    w11, w10, #0, eq
    b.lo    .Larg_err

    /* Seed default flags (both ON) once if marker is absent */
    movz    x9, #0x1000
    movk    x9, #0x409c, lsl #16         /* x9 = 0x409C1000 */
    ldr     w10, [x9]
    movz    w11, #0x4153
    movk    w11, #0x4146, lsl #16        /* w11 = 0x41464153 ("AFAS") */
    cmp     w10, w11
    b.eq    .Lseeded
    mov     w12, #1
    stp     w12, w12, [x9, #4]           /* af_peaking = 1, keep_dist = 1 (default ON) */
    stp     xzr, xzr, [x9, #0x10]        /* last_fl, pos_min, pos_max, last_bar = 0 */
    str     xzr, [x9, #0x20]             /* limit_zone = 0, active_lens_id = 0 */
    stp     xzr, xzr, [x9, #0x28]        /* cal_word, last_osd_cntpct = 0 */
    str     xzr, [x9, #0x38]             /* last_osd_pos, osd_pos_stable = 0 */
    str     wzr, [x9, #0xa4]             /* z50_lim_applied = 0 */
    stp     xzr, xzr, [x9, #0x100]       /* trap_mode, blocked, fire_cnt, state = 0 */
    dmb     ishst
    str     w11, [x9]                    /* marker last */
.Lseeded:
    mov     w9, #56                      /* sizeof(FxNativePackExports) */
    mov     w10, #1                      /* FX_NATIVE_PACK_ABI */
    stp     w10, w9, [x1]                /* abi, bytes */
    stp     xzr, xzr, [x1, #8]           /* provider_count, symbol_count */
    stp     xzr, xzr, [x1, #16]          /* providers, symbols */
    adr     x10, .Lpending
    adr     x11, .Levent
    adr     x12, .Lcontext
    stp     x11, x10, [x1, #40]          /* event, pending */
    str     x12, [x1, #32]               /* context */
    mov     w0, #0                       /* FX_OK */
    ret
.Larg_err:
    mov     w0, #1                       /* FX_ARGUMENT */
    ret
    .size af_assist_init, . - af_assist_init

    .balign 4
    .type .Levent, %function
.Levent:
    sub     w9, w1, #1
    cmp     w9, #5                       /* 1 <= event <= 6 */
    mov     w0, #1                       /* FX_ARGUMENT */
    mov     w9, #0                       /* FX_OK */
    csel    w0, w9, w0, ls
    ret

    .balign 4
    .type .Lpending, %function
.Lpending:
    mov     w0, #0
    ret

    .balign 4
.Lcontext:
    .word   0


/* uint64_t af_assist_set_flags(uint32_t af_peaking, uint32_t keep_dist, uint32_t limit_zone)
 * Bound at 0x409C0100 as FX_BIND_FUNCTION. */
/* uint64_t af_assist_set_flags(uint32_t af_peaking, uint32_t keep_dist,
 *                              uint32_t limit_zone, uint32_t uw_port)
 * Bound at 0x409C0100 as FX_BIND_FUNCTION; tail-branches to EXEC2 impl. */
    .section .text.af_assist_set_flags, "ax", %progbits
    .balign 4
    .global af_assist_set_flags
    .type af_assist_set_flags, %function
af_assist_set_flags:
    b       af_assist_set_flags_impl
    .size af_assist_set_flags, . - af_assist_set_flags


/* Hook from 0x40f09cf4 (inside FocusPeakingDisplay evaluator 0x40f09cec).
 * Replaced instruction: cbz w2, #0x40f09d08
 * Live state: w2 = effective focus mode (0=MF, 1=AF-S, 2=AF-C, ...),
 *             x9 is scratch (unused in 0x40f09cec).
 * When af_peaking == 1, bypass AF-mode gate and continue to 0x40f09d08
 * (preserving shutter/continuous/mode/zebra gates). */
    .section .text.af_assist_hook_peaking, "ax", %progbits
    .balign 4
    .global af_assist_hook_peaking
    .type af_assist_hook_peaking, %function
af_assist_hook_peaking:
    cbz     w2, .Lpeak_allow
    movz    x9, #0x1004
    movk    x9, #0x409c, lsl #16
    ldr     w9, [x9]
    cbnz    w9, .Lpeak_allow
    b       stock_peak_fallthrough
.Lpeak_allow:
    b       stock_peak_allow
    .size af_assist_hook_peaking, . - af_assist_hook_peaking


/* Hook from 0x404268b0 (inside LiveView OSD update 0x4042457c).
 * Replaced instruction: cbz w8, #0x404267d8
 * Live state: x22 = 0x0a032cfc50 (HUD state), w8 = [x22, #0x32c].
 * When keep_dist == 1 and lens reports non-zero distance (mm/ft/bar)
 * and OSD item 0xa1 is currently 0 (so an active 2s zoom bar is not
 * overwritten), fall through to 0x404268b4 (stop timer 0x23 & set 0xa1=1). */
    .section .text.af_assist_hook_dist, "ax", %progbits
    .balign 4
    .global af_assist_hook_dist
    .type af_assist_hook_dist, %function
af_assist_hook_dist:
    cbnz    w8, .Ldist_show
    movz    x9, #0x1008
    movk    x9, #0x409c, lsl #16
    ldr     w9, [x9]
    cbz     w9, .Ldist_skip
    ldrb    w11, [x22, #0x2cf]           /* bar position */
    cmp     w11, #0xff
    b.eq    .Ldist_skip                  /* invalid bar_pos -> skip */
    ldr     w9, [x22, #0x31c]            /* distance mm */
    ldr     w10, [x22, #0x320]           /* distance ft*1000 */
    orr     w9, w9, w10
    orr     w9, w9, w11
    cbz     w9, .Ldist_skip
    str     x30, [sp, #-0x10]!
    mov     w0, #0xa1
    bl      stock_get_osd_state          /* get_osd_item_state(0xa1) */
    ldr     x30, [sp], #0x10
    cmp     w0, #1
    b.hi    .Ldist_skip                  /* yield to zoom bar (2/3/4) */
    mov     w9, #1
    strb    w9, [x22, #0x32c]            /* keep dist_active = 1 for 0x40436618 */
    cbnz    w0, .Ldist_skip              /* already 1 -> keep visible */
.Ldist_show:
    b       stock_dist_show
.Ldist_skip:
    b       stock_dist_skip
    .size af_assist_hook_dist, . - af_assist_hook_dist


/* Hook from 0x40425810 (inside LiveView OSD update 0x4042457c).
 * Replaced instruction: strb w11, [x22, #0x32c]
 * Live state: x22 = 0x0a032cfc50 (HUD state); [x22,#0x2cf]=bar_pos,
 *             [x22,#0x31c]=dist_mm, [x22,#0x320]=dist_ft already stored.
 *             w8, w9, w10, w11 are live; this hook preserves x8..x15 and x30.
 * Part 1 (every frame, before the keep_dist gate): maintain cal_word for
 *   profiled FTZ lenses (AF-S 60mm Micro, AF-S 8-15mm Fisheye). Reset on
 *   lens loss, lens switch, or standby gap > 5 s. Anchor on a 2-frame-stable
 *   hardware end-stop; else slide the lens's fixed SPAN window.
 * Part 2: when keep_dist == 1 and dist_mm == 0xFFFFFFFF (AF-S / FTZ), synthesize
 *   bar_pos (1..100) from live POS (0x0A03B984D8, int32_t).
 *   Profiled lenses: fixed-span bar and 1/d dist_mm/dist_ft from canonical P
 *   once calibrated; bar 50 and dist untouched before calibration.
 *   Other lenses: dynamic pos_min/pos_max bar. */
    .section .text.af_assist_hook_bar, "ax", %progbits
    .balign 4
    .global af_assist_hook_bar
    .type af_assist_hook_bar, %function
af_assist_hook_bar:
    strb    w11, [x22, #0x32c]
    stp     x8, x9, [sp, #-0x50]!
    stp     x10, x11, [sp, #0x10]
    stp     x12, x13, [sp, #0x20]
    stp     x14, x15, [sp, #0x30]
    str     x30, [sp, #0x40]
    movz    x14, #0x1000
    movk    x14, #0x409c, lsl #16        /* x14 = state page */
    add     x15, x14, #0x28              /* x15 = &cal_word */

    /* Part 1: calibration maintenance (runs before the keep_dist gate) */
    bl      af_assist_get_profile        /* x8 = profile_ptr or 0 */
    cbz     x8, .Lbar_no_profile
    ldr     w10, [x8, #0x0c]             /* cal_state: 2=60mm, 3=8-15, 4=8-15TC */
    str     w10, [x14, #0x24]            /* active_lens_id */
    cmp     w10, #4                      /* 8-15+1.4x pending calibration */
    b.eq    .Lbar_tc_pending
    str     x8, [sp, #0x48]              /* save profile_ptr for Part 2 */
    b       .Lbar_cal_time
.Lbar_no_profile:
    bl      af_z50mc_detect              /* w8 = 5 if Z MC 50mm f/2.8, else 0 */
    str     w8, [x14, #0x24]             /* active_lens_id */
.Lbar_tc_pending:
    str     xzr, [sp, #0x48]             /* no active LUT profile for Part 2 */
    b       .Lbar_cal_reset
.Lbar_cal_time:
    mrs     x10, cntpct_el0              /* now (24 MHz) */
    ldr     x11, [x14, #0x30]            /* prev */
    str     x10, [x14, #0x30]
    cbz     x11, .Lbar_cal_lens_chk
    sub     x12, x10, x11
    movz    w13, #0x0e00
    movk    w13, #0x0727, lsl #16        /* 120000000 = 5 s */
    cmp     x12, x13
    b.ls    .Lbar_cal_lens_chk
    b       .Lbar_cal_inval              /* standby gap -> UNCALIBRATED */
.Lbar_cal_reset:
    stlr    xzr, [x15]                   /* not profiled FTZ -> cal_word = 0 */
    str     xzr, [x14, #0x30]            /* last_osd_cntpct = 0 */
    str     wzr, [x14, #0x3c]            /* osd_pos_stable = 0 */
    b       .Lbar_cal_done
.Lbar_cal_lens_chk:
    ldar    x11, [x15]
    lsr     x12, x11, #32                /* current cal_state */
    cbz     w12, .Lbar_cal_frame
    ldr     w13, [x8, #0x0c]             /* expected cal_state for this lens */
    cmp     w12, w13
    b.eq    .Lbar_cal_frame
.Lbar_cal_inval:
    stlr    xzr, [x15]                   /* lens changed -> UNCALIBRATED */
    str     wzr, [x14, #0x3c]            /* osd_pos_stable = 0 */
    b       .Lbar_cal_done
.Lbar_cal_frame:
    movz    x9, #0x84d8
    movk    x9, #0x03b9, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w12, [x9]                    /* w12 = osd_pos (POS, int32_t) */
    ldr     w13, [x14, #0x3c]            /* osd_pos_stable counter */
    cbz     w13, .Lbar_pos_seed          /* unseeded: never compare to stale POS */
    ldr     w9, [x14, #0x38]             /* last_osd_pos */
    cmp     w12, w9
    b.ne    .Lbar_pos_seed
    mov     w9, #2
    str     w9, [x14, #0x3c]             /* stable (2+ identical frames) */
    mov     w13, #1                      /* w13 = stable flag */
    b       .Lbar_pos_chk
.Lbar_pos_seed:
    str     w12, [x14, #0x38]            /* last_osd_pos = osd_pos */
    mov     w9, #1
    str     w9, [x14, #0x3c]             /* seeded: one frame seen */
    mov     w13, wzr                     /* w13 = not stable yet */
.Lbar_pos_chk:
    movz    x9, #0x6aac
    movk    x9, #0x045b, lsl #16
    movk    x9, #0x000a, lsl #32
    ldrb    w9, [x9]                     /* hardware end-stop: bit3 active, bit2 NEAR */
    tbz     w9, #3, .Lbar_slide
    cbz     w13, .Lbar_slide             /* active but POS not yet stable */
    ldr     w10, [x8, #0x1c]             /* profile->flags (bit0 = far-only) */
    tst     w9, #4                       /* NEAR end-stop? */
    b.eq    .Lbar_anchor_far
    tbnz    w10, #0, .Lbar_cal_done      /* far-only: ignore NEAR end-stop */
    ldr     w11, [x8, #4]                /* p_mfd */
    sub     w13, w12, w11                /* NEAR: osd_pos - p_mfd */
    b       .Lbar_anchor_store
.Lbar_anchor_far:
    ldr     w10, [x8]                    /* p_inf */
    sub     w13, w12, w10                /* FAR:  osd_pos - p_inf */
.Lbar_anchor_store:
    ldr     w10, [x8, #0x0c]             /* profile->cal_state */
    orr     x13, x13, x10, lsl #32
.Lbar_anchor_retry:
    ldaxr   x11, [x15]
    cmp     x11, x13
    b.eq    .Lbar_cal_clrex              /* unchanged -> no write */
    stlxr   w9, x13, [x15]
    cbnz    w9, .Lbar_anchor_retry
    b       .Lbar_cal_done
.Lbar_slide:
    ldp     w9, w10, [x8]                /* w9 = p_inf, w10 = p_mfd */
    ldr     w11, [x8, #0x1c]             /* profile->flags */
    tbz     w11, #0, .Lbar_slide_go
    movz    w10, #0x0400, lsl #16        /* far-only: disable high-side slide */
.Lbar_slide_go:
    ldr     w8, [x8, #0x0c]              /* w8 = expected cal_state */
.Lbar_slide_loop:
    ldaxr   x11, [x15]
    lsr     x13, x11, #32                /* cal_state */
    cmp     w13, w8
    b.ne    .Lbar_cal_clrex              /* uncalibrated or other lens */
    sub     w13, w12, w11                /* p_canon = osd_pos - pos_offset */
    cmp     w13, w9
    b.lt    .Lbar_slide_lo
    cmp     w13, w10
    b.gt    .Lbar_slide_hi
.Lbar_cal_clrex:
    clrex
    b       .Lbar_cal_done
.Lbar_slide_lo:
    sub     w13, w12, w9                 /* pos_offset = osd_pos - p_inf */
    b       .Lbar_slide_store
.Lbar_slide_hi:
    sub     w13, w12, w10                /* pos_offset = osd_pos - p_mfd */
.Lbar_slide_store:
    orr     x13, x13, x8, lsl #32        /* keep cal_state, new pos_offset */
    stlxr   w11, x13, [x15]
    cbnz    w11, .Lbar_slide_loop
.Lbar_cal_done:
    bl      af_z50mc_sync_native_lim     /* sync Z-mount native limiter DRAM state */

    /* Part 2: HUD bar and distance synthesis */
    ldrb    w8, [x22, #0x2cf]            /* raw stock bar_pos */
    str     w8, [x14, #0x0c]             /* save raw_bar */
    ldr     w9, [x14, #0x08]             /* keep_dist: 0=OFF, 1=Dist, 2=DoF */
    cbz     w9, .Lbar_done               /* keep_dist == 0 -> stock */
    ldr     w9, [x22, #0x31c]            /* dist_mm */
    cmn     w9, #1                       /* dist_mm == 0xFFFFFFFF (AF-S / FTZ)? */
    b.eq    .Lbar_synth
    sub     w9, w8, #1
    cmp     w9, #99
    b.ls    .Lbar_dof_chk                /* 1..100 with valid dist_mm -> native Z-mount */
.Lbar_synth:
    movz    x15, #0x84d4
    movk    x15, #0x03b9, lsl #16
    movk    x15, #0x000a, lsl #32
    ldr     w8, [x15]                    /* w8 = FLENGTH */
    cbz     w8, .Lbar_dof_chk            /* no CPU lens -> check DoF only */
    ldr     w9, [x15, #4]                /* w9 = POS (int32_t) */
    ldr     x15, [sp, #0x48]             /* profile_ptr (or 0) */
    cbnz    x15, .Lbar_profiled
    ldr     w15, [x14, #0x10]            /* last_fl */
    cmp     w8, w15
    b.ne    .Lbar_new_lens
    ldp     w8, w15, [x14, #0x14]        /* w8 = pos_min, w15 = pos_max */
    b       .Lbar_expand
.Lbar_new_lens:
    str     w8, [x14, #0x10]             /* save last_fl */
    mov     w8, w9
    mov     w15, w9
.Lbar_expand:
    cmp     w9, w8
    csel    w8, w9, w8, lt               /* pos_min = min(pos_min, POS) */
    cmp     w9, w15
    csel    w15, w9, w15, gt             /* pos_max = max(pos_max, POS) */
    stp     w8, w15, [x14, #0x14]
    sub     w8, w15, w8                  /* span = pos_max - pos_min */
    cmp     w8, #16
    b.lt    .Lbar_mid
    sub     w9, w15, w9                  /* num = pos_max - POS (0..span) */
    movz    w15, #99
    umull   x9, w9, w15                  /* num * 99 */
    udiv    x9, x9, x8                   /* 0..99 */
    add     w8, w9, #1                   /* 1..100 */
    b       .Lbar_save
.Lbar_mid:
    movz    w8, #50
.Lbar_save:
    str     w8, [x14, #0x1c]             /* last_bar */
    strb    w8, [x22, #0x2cf]            /* bar_pos */
    b       .Lbar_dof_chk
.Lbar_profiled:
    str     w8, [x14, #0x10]             /* last_fl */
    add     x10, x14, #0x28
    ldar    x10, [x10]                   /* cal_word (w10 = pos_offset) */
    lsr     x11, x10, #32                /* cal_state */
    ldr     w12, [x15, #0x0c]            /* expected cal_state */
    cmp     w11, w12
    b.eq    .Lbar_prof_cal
    movz    w8, #50                      /* uncalibrated: neutral bar, dist untouched */
    b       .Lbar_save
.Lbar_prof_cal:
    sub     w9, w9, w10                  /* P_canon = POS - pos_offset */
    ldp     w12, w13, [x15]              /* w12 = p_inf, w13 = p_mfd */
    cmp     w9, w12
    csel    w9, w12, w9, lt
    cmp     w9, w13
    csel    w9, w13, w9, gt              /* w9 = clamped P_canon */
    /* Mode A: for 8-15mm (cal_state==3) with UW limiter active (limit_zone 1..3),
     * show hyperfocal deviation centered at 50 (±200 steps -> 1..100). */
    cmp     w11, #3
    b.ne    .Lbar_prof_stdbar
    ldr     w8, [x14, #0x20]             /* limit_zone */
    cbz     w8, .Lbar_prof_stdbar
    stp     x9, x13, [sp, #-0x10]!       /* preserve P_canon, p_mfd */
    bl      af_815_get_hyperfocal        /* w8 = POS_H or 0 */
    ldp     x9, x13, [sp], #0x10
    cbz     w8, .Lbar_prof_stdbar
    sub     w8, w8, w9                   /* delta = POS_H - P_canon (+ = far) */
    asr     w8, w8, #2                   /* delta / 4 */
    add     w8, w8, #50                  /* centered at 50 */
    cmp     w8, #1
    mov     w12, #1
    csel    w8, w12, w8, lt
    cmp     w8, #100
    mov     w12, #100
    csel    w8, w12, w8, gt
    b       .Lbar_prof_storebar
.Lbar_prof_stdbar:
    sub     w8, w13, w9                  /* 0..span */
    movz    w12, #99
    umull   x8, w8, w12
    ldr     w12, [x15, #0x08]            /* fixed optical SPAN */
    udiv    x8, x8, x12
    add     w8, w8, #1                   /* 1..100 */
.Lbar_prof_storebar:
    str     w8, [x14, #0x1c]             /* last_bar */
    strb    w8, [x22, #0x2cf]            /* bar_pos */
    /* Synthesize dist_mm & dist_ft from P_canon (w9) using the
     * profile's piecewise-linear 1/d LUT. */
    ldr     w8, [x15, #0x10]             /* inf_thresh */
    cmp     w9, w8
    b.le    .Lbar_inf
    cmp     w9, w13                      /* p_mfd */
    b.ge    .Lbar_mfd
    ldrsw   x14, [x15, #0x18]            /* lut_off from profile */
    add     x14, x15, x14
.Llut_loop:
    ldr     w13, [x14, #8]               /* p1 */
    cmp     w9, w13
    b.le    .Llut_hit
    add     x14, x14, #8
    b       .Llut_loop
.Llut_hit:
    ldp     w8, w12, [x14]               /* w8 = p0, w12 = v0 */
    ldp     w13, w15, [x14, #8]          /* w13 = p1, w15 = v1 */
    sub     w9, w9, w8                   /* dx = P - p0 */
    sub     w13, w13, w8                 /* dp = p1 - p0 */
    sub     w15, w15, w12                /* dv = v1 - v0 */
    umull   x9, w9, w15                  /* dx * dv */
    udiv    x9, x9, x13                  /* (dx * dv) / dp */
    add     w9, w12, w9                  /* inv_d = 1e9 / d_mm */
    cbz     w9, .Lbar_inf
    movz    w8, #0xca00
    movk    w8, #0x3b9a, lsl #16         /* 1,000,000,000 */
    add     w8, w8, w9, lsr #1           /* + inv_d / 2 (round) */
    udiv    w8, w8, w9                   /* dist_mm */
    b       .Lbar_to_ft
.Lbar_mfd:
    ldr     w8, [x15, #0x14]             /* profile->mfd_mm */
.Lbar_to_ft:
    movz    w15, #3281
    umull   x9, w8, w15
    movz    w15, #1000
    udiv    x9, x9, x15                  /* dist_ft (ft * 1000) */
    b       .Lbar_store_dist
.Lbar_inf:
    mov     w8, wzr                      /* 0 = infinity symbol */
    mov     w9, wzr
.Lbar_store_dist:
    str     w8, [x22, #0x31c]
    str     w9, [x22, #0x320]
.Lbar_dof_chk:
    movz    x14, #0x1000
    movk    x14, #0x409c, lsl #16        /* reload state page (LUT loop clobbers x14) */
    ldr     w9, [x14, #0x08]             /* keep_dist */
    cmp     w9, #2
    b.ne    .Lbar_done
    bl      af_pdaf_dof_meter            /* overwrite bar_pos ONLY; keep real dist_mm */
.Lbar_done:
    bl      af_trap_lv_tick
    ldr     x30, [sp, #0x40]
    ldp     x14, x15, [sp, #0x30]
    ldp     x12, x13, [sp, #0x20]
    ldp     x10, x11, [sp, #0x10]
    ldp     x8, x9, [sp], #0x50
    b       stock_bar_next
    .size af_assist_hook_bar, . - af_assist_hook_bar


/* Hook from 0x40436754 (inside Focus Distance Indicator renderer 0x40435f88).
 * Replaced instruction: cbnz w8, #0x404367cc
 * Live state: x23 = 0x0a032cfc50 (HUD state), w5 = bar_pos ([x23, #0x2cf]),
 *             w8 = hide decision (0 = show, nonzero = hide). x8 is dead after.
 * Note: DISP/playback/menu gate at 0x4043609c and magnify gate at 0x40436720
 * already ran before 0x40436754. When keep_dist == 1, bar_pos is 1..100, and
 * OSD 0xa1 is not a zoom bar (<= 1), keep the Focus Distance Indicator visible. */
/* Hook from 0x4043674c (preimage: tbnz w9, #0, #0x404367cc = 09040037).
 * Replaces both the AF-ON/half-press hide gate (w9) and the general hide
 * gate (w8 | w11). When keep_dist != 0, bar_pos is 1..100, and OSD 0xa1
 * is not a zoom bar (<= 1), keeps the Focus Distance / DoF Indicator
 * visible continuously — including while holding AF-ON or half-pressing. */
    .section .text.af_assist_hook_show, "ax", %progbits
    .balign 4
    .global af_assist_hook_show
    .type af_assist_hook_show, %function
af_assist_hook_show:
    orr     w8, w8, w9
    orr     w8, w8, w11
    cbz     w8, .Lshow_yes
    movz    x8, #0x1008
    movk    x8, #0x409c, lsl #16
    ldr     w8, [x8]
    cbz     w8, .Lshow_no                /* keep_dist == 0 -> stock hide */
    sub     w8, w5, #1
    cmp     w8, #99
    b.hi    .Lshow_no                    /* bar_pos not in 1..100 -> hide */
    ldrb    w8, [x23, #0x2bc]            /* 0xa1 OSD state */
    cmp     w8, #1
    b.hi    .Lshow_no                    /* yield to zoom bar (2/3/4) */
.Lshow_yes:
    b       stock_show_yes
.Lshow_no:
    b       stock_show_no
    .size af_assist_hook_show, . - af_assist_hook_show


/* Shared pure-leaf helper at 0x409C0640.
 * Zero stack usage; clobbers ONLY x8..x13.
 * Returns w8 = 1 and (w12=zone_min, w13=zone_max) in live POS coordinates when
 * the 60mm FTZ limiter is active and calibrated, or w8 = 0 otherwise
 * (fail-open: zone OFF, other lens, or cal_state == 0).
 * LUT bounds are canonical; finite bounds get + pos_offset (cal_word[31:0]).
 * Sentinel bounds (|bound| >= 67108864) stay unchanged. */
    .section .text.af_limit_get_bounds, "ax", %progbits
    .balign 4
    .global af_limit_get_bounds
    .type af_limit_get_bounds, %function
af_limit_get_bounds:
    movz    x9, #0x1020
    movk    x9, #0x409c, lsl #16
    ldar    w8, [x9]                     /* limit_zone */
    cbz     w8, .Llim_off
    cmp     w8, #3
    b.hi    .Llim_off
    ldr     w10, [x9, #4]                /* active_lens_id (2=60mm, 3=8-15mm) */
    cmp     w10, #2
    b.ne    af_limit_get_bounds_815
    add     x9, x9, #8                   /* &cal_word */
    ldar    x10, [x9]                    /* cal_word: w10 = pos_offset */
    lsr     x11, x10, #32                /* cal_state */
    cmp     w11, #2                      /* 60mm EXACT_ENDSTOP only */
    b.ne    .Llim_off                    /* UNCALIBRATED or other lens -> fail-open */
    adr     x9, .Llimit_lut
    add     x9, x9, x8, lsl #3
    ldp     w12, w13, [x9]               /* w12 = zone_min, w13 = zone_max */
    movz    w11, #0x0400, lsl #16        /* +67108864 */
    neg     w9, w11                      /* -67108864 */
    cmp     w12, w9
    b.le    .Llim_max
    cmp     w12, w11
    b.ge    .Llim_max
    add     w12, w12, w10                /* finite zone_min */
.Llim_max:
    cmp     w13, w9
    b.le    .Llim_ok
    cmp     w13, w11
    b.ge    .Llim_ok
    add     w13, w13, w10                /* finite zone_max */
.Llim_ok:
    mov     w8, #1
    ret
.Llim_off:
    mov     w8, wzr
    ret
    .balign 8
.Llimit_lut:
    .word   -100000000,  100000000       /* 0: OFF (|bound|*10 safe in i32) */
    .word   -100000000,  337             /* 1: FAR (0.5m - Inf) */
    .word   -1043,       2166            /* 2: MID (0.3m - 1.0m) */
    .word    2530,       100000000       /* 3: MACRO (0.185m - 0.28m) */
    .size af_limit_get_bounds, . - af_limit_get_bounds


/* Hook 1 from 0x40DF1FDC (preimage: mov w9, #0xe900 = 09209d52). */
    .section .text.af_limit_hook_soft_bounds, "ax", %progbits
    .balign 4
    .global af_limit_hook_soft_bounds
    .type af_limit_hook_soft_bounds, %function
af_limit_hook_soft_bounds:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    cbz     w8, .Lsoft_stock
    str     w13, [x0]
    str     w12, [x1]
    mov     w0, #1
    ret
.Lsoft_stock:
    movz    w9, #0xe900
    b       stock_limit_soft_bounds_next
    .size af_limit_hook_soft_bounds, . - af_limit_hook_soft_bounds


/* Hook 2 from 0x40DD5CE4 (preimage: ldr w8, [x1, #0x88] = 288840b9). */
    .section .text.af_limit_hook_caf_min, "ax", %progbits
    .balign 4
    .global af_limit_hook_caf_min
    .type af_limit_hook_caf_min, %function
af_limit_hook_caf_min:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    cbz     w8, .Lcaf_min_stock
    sxtw    x0, w12
    ret
.Lcaf_min_stock:
    ldrsw   x0, [x1, #0x88]
    ret
    .size af_limit_hook_caf_min, . - af_limit_hook_caf_min


/* Hook 3 from 0x40DD5D7C (preimage: ldr w8, [x1, #0x94] = 289440b9). */
    .section .text.af_limit_hook_caf_max, "ax", %progbits
    .balign 4
    .global af_limit_hook_caf_max
    .type af_limit_hook_caf_max, %function
af_limit_hook_caf_max:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    cbz     w8, .Lcaf_max_stock
    sxtw    x0, w13
    ret
.Lcaf_max_stock:
    ldrsw   x0, [x1, #0x94]
    ret
    .size af_limit_hook_caf_max, . - af_limit_hook_caf_max


/* Hook 4 from 0x40DEF08C (preimage: ldr w9, [x0, #0x24] = 092440b9).
 * x0, x1, and v0/d0 are LIVE; do not touch them or [x0, #0x24]. */
    .section .text.af_limit_hook_drive_clamp, "ax", %progbits
    .balign 4
    .global af_limit_hook_drive_clamp
    .type af_limit_hook_drive_clamp, %function
af_limit_hook_drive_clamp:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    ldr     w14, [x0, #0x24]
    cbz     w8, .Lclamp_done
    cmp     w14, w12
    csel    w14, w12, w14, lt
    cmp     w14, w13
    csel    w14, w13, w14, gt
.Lclamp_done:
    mov     w9, w14
    b       stock_limit_drive_clamp_next
    .size af_limit_hook_drive_clamp, . - af_limit_hook_drive_clamp


/* Hook 5 from 0x40DEE0F8 (preimage: mov x8, #0x1f18 = 08e383d2).
 * Stops CMD 5 within ±12 steps of a soft wall, and when moving toward a
 * finite soft wall (dist < 16,773,120) caps open-loop velocity [x19, #0x20]
 * to clamp(dist, 54, 501) << 12 ([221,184 .. 2,052,096]). Open hardware
 * endstops (±100,000,000 sentinel) keep stock speed. */
    .section .text.af_limit_hook_cmd5_gate, "ax", %progbits
    .balign 4
    .global af_limit_hook_cmd5_gate
    .type af_limit_hook_cmd5_gate, %function
af_limit_hook_cmd5_gate:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    cbz     w8, .Lcmd5_allow
    movz    x10, #0x1f20
    movk    x10, #0x037d, lsl #16
    movk    x10, #0x000a, lsl #32
    ldr     w10, [x10]                   /* live POS */
    ldr     w11, [x19, #0x20]            /* signed velocity */
    cmp     w11, #0
    b.gt    .Lcmd5_near
    b.lt    .Lcmd5_far
    b       .Lcmd5_allow
.Lcmd5_near:
    sub     w9, w13, w10                 /* dist = zone_max - POS */
    b       .Lcmd5_check
.Lcmd5_far:
    sub     w9, w10, w12                 /* dist = POS - zone_min */
.Lcmd5_check:
    cmp     w9, #12
    b.le    .Lcmd5_stop
    cmp     w9, #0xfff, lsl #12          /* open hardware endstop sentinel? */
    b.hs    .Lcmd5_allow
    movz    w14, #54
    cmp     w9, w14
    csel    w9, w14, w9, lt
    movz    w14, #501
    cmp     w9, w14
    csel    w9, w14, w9, gt
    lsl     w9, w9, #12                  /* cap in [221184, 2052096] */
    cmp     w11, #0
    b.lt    .Lcmd5_clamp_far
    cmp     w11, w9
    b.le    .Lcmd5_allow
    str     w9, [x19, #0x20]
    b       .Lcmd5_allow
.Lcmd5_clamp_far:
    neg     w9, w9
    cmp     w11, w9
    b.ge    .Lcmd5_allow
    str     w9, [x19, #0x20]
.Lcmd5_allow:
    movz    x8, #0x1f18
    b       stock_limit_cmd5_next
.Lcmd5_stop:
    b       stock_limit_cmd5_stop
    .size af_limit_hook_cmd5_gate, . - af_limit_hook_cmd5_gate


/* Hook 6 from 0x4107A3C8 (preimage: tbnz w21, #3, #0x4107a3d4 = 75001837).
 * Live state: w21 = hardware end-stop byte (bit3 = active, bit2 = NEAR),
 *             x19 = packet ([x19] = packet POS, [x19, #0x2c] = end-stop output).
 * Preserves x19, x20, x21. Uses x8..x15 only.
 * Step A: update cal_word for profiled FTZ lenses (even when limit_zone == 0).
 *   End-stop active: anchor. Else: slide the lens's fixed SPAN window.
 * Step B: write the end-stop output (hardware, or limiter bounds). */
    .section .text.af_limit_hook_endstop_pdaf, "ax", %progbits
    .balign 4
    .global af_limit_hook_endstop_pdaf
    .type af_limit_hook_endstop_pdaf, %function
af_limit_hook_endstop_pdaf:
    mov     x15, x30
    bl      af_assist_get_profile        /* x8 = profile_ptr or 0 */
    mov     x30, x15
    cbz     x8, .Lpdaf_step_b
    movz    x14, #0x1028
    movk    x14, #0x409c, lsl #16        /* x14 = &cal_word */
    ldr     w10, [x19]                   /* packet POS */
    ldp     w12, w13, [x8]               /* w12 = p_inf, w13 = p_mfd */
    ldr     w11, [x8, #0x1c]             /* w11 = profile->flags (bit0 = far-only) */
    ldr     w8, [x8, #0x0c]              /* w8 = profile->cal_state */
    cmp     w8, #4                       /* 8-15+1.4x pending calibration */
    b.eq    .Lpdaf_step_b
    tbz     w21, #3, .Lpdaf_slide
    tst     w21, #4                      /* NEAR end-stop? */
    b.eq    .Lpdaf_anchor_far
    tbnz    w11, #0, .Lpdaf_step_b       /* far-only: ignore NEAR end-stop */
    sub     w10, w10, w13                /* NEAR: POS - p_mfd */
    b       .Lpdaf_anchor_store
.Lpdaf_anchor_far:
    sub     w10, w10, w12                /* FAR:  POS - p_inf */
.Lpdaf_anchor_store:
    orr     x10, x10, x8, lsl #32        /* cal_state << 32 | pos_offset */
    stlr    x10, [x14]
    b       .Lpdaf_step_b
.Lpdaf_slide:
    tbz     w11, #0, .Lpdaf_slide_loop
    movz    w13, #0x0400, lsl #16        /* far-only: disable high-side slide */
.Lpdaf_slide_loop:
    ldaxr   x11, [x14]
    lsr     x9, x11, #32                 /* cal_state */
    cmp     w9, w8
    b.ne    .Lpdaf_clrex                 /* uncalibrated or other lens */
    sub     w9, w10, w11                 /* p_canon = POS - pos_offset */
    cmp     w9, w12
    b.lt    .Lpdaf_slide_lo
    cmp     w9, w13
    b.gt    .Lpdaf_slide_hi
.Lpdaf_clrex:
    clrex
    b       .Lpdaf_step_b
.Lpdaf_slide_lo:
    sub     w9, w10, w12                 /* pos_offset = POS - p_inf */
    b       .Lpdaf_slide_store
.Lpdaf_slide_hi:
    sub     w9, w10, w13                 /* pos_offset = POS - p_mfd */
.Lpdaf_slide_store:
    orr     x15, x9, x8, lsl #32         /* keep cal_state, new pos_offset */
    stlxr   w9, x15, [x14]
    cbnz    w9, .Lpdaf_slide_loop
.Lpdaf_step_b:
    tbz     w21, #3, .Lpdaf_soft
    mov     w9, #2                       /* FAR */
    mov     w10, #1                      /* NEAR */
    tst     w21, #4
    csel    w9, w10, w9, ne
    b       .Lpdaf_store
.Lpdaf_soft:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    mov     w9, wzr
    cbz     w8, .Lpdaf_store
    ldr     w10, [x19]                   /* packet POS */
    sub     w11, w13, #12
    cmp     w10, w11
    b.lt    .Lpdaf_check_far
    mov     w9, #1                       /* NEAR */
    b       .Lpdaf_store
.Lpdaf_check_far:
    add     w11, w12, #12
    cmp     w10, w11
    b.gt    .Lpdaf_store
    mov     w9, #2                       /* FAR */
.Lpdaf_store:
    str     w9, [x19, #0x2c]
    b       stock_limit_pdaf_next
    .size af_limit_hook_endstop_pdaf, . - af_limit_hook_endstop_pdaf


/* Hook 7 from 0x40DF2248 (preimage: mov w0, wzr = e0031f2a).
 * Pure position-based virtual endstop (±12 steps), aligned with endstop_pdaf,
 * endstop_c0, and cmd5_gate stop threshold. */
    .section .text.af_limit_hook_endstop_caf, "ax", %progbits
    .balign 4
    .global af_limit_hook_endstop_caf
    .type af_limit_hook_endstop_caf, %function
af_limit_hook_endstop_caf:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    mov     w0, wzr
    cbz     w8, .Lcaf_end_next
    movz    x10, #0x1f20
    movk    x10, #0x037d, lsl #16
    movk    x10, #0x000a, lsl #32
    ldr     w10, [x10]                   /* live POS */
    sub     w11, w13, #12
    cmp     w10, w11
    b.lt    .Lcaf_end_far
    mov     w0, #2                       /* NEAR (inverted enum) */
    b       .Lcaf_end_next
.Lcaf_end_far:
    add     w11, w12, #12
    cmp     w10, w11
    b.gt    .Lcaf_end_next
    mov     w0, #1                       /* FAR (inverted enum) */
.Lcaf_end_next:
    b       stock_limit_caf_next
    .size af_limit_hook_endstop_caf, . - af_limit_hook_endstop_caf


/* Hook from 0x40DD0524 (preimage: cbz w8, #0x40dd0518 = a8ffff34).
 * State 4 -> State 5 transition: when neither endstop was hit during
 * State 3 wobble, stock forces dir = 0 (FAR). For 60mm Zone 3 when
 * P_canon < 4975, select NEAR (1) instead so AF-C searches near first. */
    .section .text.af_limit_hook_st4_dir, "ax", %progbits
    .balign 4
    .global af_limit_hook_st4_dir
    .type af_limit_hook_st4_dir, %function
af_limit_hook_st4_dir:
    cbnz    w8, .Lst4_near
    bl      af_60mm_z3_offset
    cbz     w8, .Lst4_far
    cbnz    w11, .Lst4_near
.Lst4_far:
    b       stock_st4_dir_far
.Lst4_near:
    b       stock_st4_dir_near
    .size af_limit_hook_st4_dir, . - af_limit_hook_st4_dir


/* Hook 8 from 0x40DF09B8 (preimage: mov x8, #0x2a58 = 084b85d2).
 * Never writes 0x0a037d2a58 (a write would desync shadow cache 0x0a037d2764).
 * Non-FTZ: stock read of the cached end-stop.
 * FTZ: use the live hardware end-stop byte; else limiter bounds (0 when OFF
 * or uncalibrated), ignoring the cache. */
    .section .text.af_limit_hook_endstop_c0, "ax", %progbits
    .balign 4
    .global af_limit_hook_endstop_c0
    .type af_limit_hook_endstop_c0, %function
af_limit_hook_endstop_c0:
    movz    x8, #0x58e0
    movk    x8, #0x045a, lsl #16
    movk    x8, #0x000a, lsl #32
    ldr     w8, [x8]                     /* mount type */
    cmp     w8, #3                       /* 3 = F-mount via FTZ */
    b.eq    .Lc0_ftz
    movz    x8, #0x2a58
    movk    x8, #0x037d, lsl #16
    movk    x8, #0x000a, lsl #32
    ldr     w0, [x8]                     /* stock cached hardware end-stop */
    ret
.Lc0_ftz:
    movz    x8, #0x6aac
    movk    x8, #0x045b, lsl #16
    movk    x8, #0x000a, lsl #32
    ldrb    w8, [x8]                     /* hardware end-stop: bit3 active, bit2 NEAR */
    tbz     w8, #3, .Lc0_soft
    mov     w0, #2                       /* FAR */
    mov     w9, #1                       /* NEAR */
    tst     w8, #4
    csel    w0, w9, w0, ne
    ret
.Lc0_soft:
    mov     x15, x30
    bl      af_limit_get_bounds
    mov     x30, x15
    mov     w0, wzr
    cbz     w8, .Lc0_ret
    movz    x10, #0x1f20
    movk    x10, #0x037d, lsl #16
    movk    x10, #0x000a, lsl #32
    ldr     w10, [x10]                   /* live POS */
    sub     w11, w13, #12
    cmp     w10, w11
    b.lt    .Lc0_far
    mov     w0, #1                       /* NEAR */
    ret
.Lc0_far:
    add     w11, w12, #12
    cmp     w10, w11
    b.gt    .Lc0_ret
    mov     w0, #2                       /* FAR */
.Lc0_ret:
    ret
    .size af_limit_hook_endstop_c0, . - af_limit_hook_endstop_c0


/* Shared pure-leaf lens-profile detector at 0x409C0B60.
 * Zero stack usage; clobbers ONLY x8..x10.
 * Returns x8 = pointer to 32-byte LensProfile for supported FTZ lenses, or 0.
 * Profile layout:
 *   +0x00: int32_t  p_inf      +0x04: int32_t  p_mfd
 *   +0x08: uint32_t span       +0x0c: uint32_t cal_state (2=60mm, 3=8-15, 4=8-15TC)
 *   +0x10: int32_t  inf_thresh +0x14: uint32_t mfd_mm
 *   +0x18: int32_t  lut_off    +0x1c: uint32_t flags (bit0 = far-endstop only) */
    .section .text.af_assist_get_profile, "ax", %progbits
    .balign 4
    .global af_assist_get_profile
    .type af_assist_get_profile, %function
af_assist_get_profile:
    movz    x9, #0x58e0
    movk    x9, #0x045a, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w9, [x9]                     /* mount type */
    cmp     w9, #3                       /* 3 = F-mount via FTZ */
    b.ne    .Lprof_none
    movz    x9, #0x5984
    movk    x9, #0x045a, lsl #16
    movk    x9, #0x000a, lsl #32
    ldrb    w9, [x9]                     /* lens comm ready */
    cbz     w9, .Lprof_none
    movz    x9, #0x84d4
    movk    x9, #0x03b9, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w9, [x9]                     /* FLENGTH */
    movz    w10, #15200                  /* AF-S 60mm f/2.8G Micro */
    cmp     w9, w10
    b.ne    .Lprof_chk_815
    adr     x8, .Lprof_60mm
    ret
.Lprof_chk_815:
    mov     w8, w9                       /* save FLENGTH in w8 */
    movz    x9, #0x5918                  /* 0x0A045A5800 + 0x118: ASCII lens name */
    movk    x9, #0x045a, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     x9, [x9]
    movz    x10, #0x2d38                 /* "8-15mm f" = 0x66206d6d35312d38 */
    movk    x10, #0x3531, lsl #16
    movk    x10, #0x6d6d, lsl #32
    movk    x10, #0x6620, lsl #48
    cmp     x9, x10
    b.ne    .Lprof_none
    cmp     w8, #4000                    /* bare 8-15mm FLENGTH <= 3800; 1.4x TC > 4000 */
    b.hi    .Lprof_ret_815tc
    movz    x8, #0xc6fc
    movk    x8, #0x03d7, lsl #16
    movk    x8, #0x000a, lsl #32         /* 0x0A03D7C6FC = DSID 0x2104 max_FNumber */
    ldp     w9, w10, [x8]                /* w9 = denom, w10 = numer */
    cbz     w9, .Lprof_ret_815
    mov     w8, #12
    smull   x10, w10, w8                 /* numer * 12 */
    mov     w8, #55
    umull   x9, w9, w8                   /* denom * 55 (Av > 4.58 -> 1.4x TC) */
    cmp     x10, x9
    b.gt    .Lprof_ret_815tc
.Lprof_ret_815:
    adr     x8, .Lprof_815mm
    ret
.Lprof_ret_815tc:
    adr     x8, .Lprof_815tc
    ret
.Lprof_none:
    mov     x8, xzr
    ret
    .balign 8
.Lprof_60mm:
    .word   -2409, 5015, 7424, 2
    .word   -2349, 185, .Llut_60mm - .Lprof_60mm, 0
.Lprof_815mm:
    .word   0, 3165, 3165, 3
    .word   392, 160, af_lut_815mm - .Lprof_815mm, 1
.Lprof_815tc:
    .word   0, 3165, 3165, 4
    .word   392, 160, af_lut_815mm - .Lprof_815tc, 1
.Llut_60mm:
    .word   -2409, 0
    .word   -1043, 1000000
    .word     337, 2000000
    .word    2166, 3333333
    .word    4438, 5000000
    .word    5015, 5405405
    .global af_lut_815mm
af_lut_815mm:
    .word     392, 0                     /* inf (AF infinity) */
    .word     670, 2000000               /* 0.50 m */
    .word     803, 2500000               /* 0.40 m */
    .word     894, 2857143               /* 0.35 m */
    .word    1000, 3333333               /* 0.30 m */
    .word    2994, 6250000               /* 0.16 m (MFD) */
    .word    3165, 6250000               /* near hard-stop guard */
    .size af_assist_get_profile, . - af_assist_get_profile


/* Shared pure-leaf live F-number helper: reads DSID 0x2103 (0x0A03D7C6F4)
 * and looks up stock F-number*100 table (0x4165FABC).
 * Clobbers ONLY x9..x11. Returns w9 = N100 (e.g. 1100 for f/11) or 0. */
    .section .text.af_assist_815_uw, "ax", %progbits
    .balign 4
    .global af_get_live_n100
    .type af_get_live_n100, %function
af_get_live_n100:
    movz    x9, #0xc6f4
    movk    x9, #0x03d7, lsl #16
    movk    x9, #0x000a, lsl #32         /* 0x0A03D7C6F4 = DSID 0x2103 live F-number */
    ldp     w9, w10, [x9]                /* w9 = denom, w10 = numer (signed) */
    cbz     w9, .Ln100_fail
    mov     w11, #6
    smull   x10, w10, w11                /* numer * 6 */
    uxtw    x9, w9                       /* denom (u64) */
    sdiv    x10, x10, x9                 /* n6 = (numer * 6) / denom */
    add     w10, w10, #12                /* idx = n6 + 12 */
    cmp     w10, #0
    csel    w10, wzr, w10, lt
    mov     w11, #96
    cmp     w10, w11
    csel    w10, w11, w10, gt            /* clamp idx to 0..96 */
    movz    x9, #0xfabc
    movk    x9, #0x4165, lsl #16         /* 0x4165FABC = stock F-number*100 table */
    ldr     w9, [x9, w10, uxtw #2]       /* w9 = N100 */
    ret
.Ln100_fail:
    mov     w9, wzr
    ret
    .size af_get_live_n100, . - af_get_live_n100


/* Underwater dome-port hyperfocal helper for AF-S 8-15mm.
 * Howshot 140mm dome + 20mm ext ring (D_inf = 373 mm, V_inf = 2,680,965),
 * f = 15 mm, Z8 strict CoC = 0.015 mm -> dV = (N100 * 2000 + 1) / 3.
 * Zero stack; clobbers ONLY x8..x13 (preserves x30 via x12 across helper).
 * Returns w8 = canonical POS_H (392..2994) or 0 if live aperture invalid. */
    .balign 4
    .global af_815_get_hyperfocal
    .type af_815_get_hyperfocal, %function
af_815_get_hyperfocal:
    mov     x12, x30
    bl      af_get_live_n100             /* w9 = N100 or 0 (clobbers x9..x11) */
    mov     x30, x12
    cbz     w9, .Lhyp_fail
    movz    w10, #2000
    umull   x9, w9, w10                  /* N100 * 2000 */
    add     x9, x9, #1
    mov     x10, #3
    udiv    x9, x9, x10                  /* dV = (N100 * 2000 + 1) / 3 */
    movz    x10, #0x10a0
    movk    x10, #0x409c, lsl #16
    ldr     w11, [x10]                   /* uw_port: 3=NA140, 4=D230, else HS140 */
    movz    w10, #0xe885
    movk    w10, #0x0028, lsl #16        /* HS140: V_DOME_INF = 2,680,965 (373mm) */
    cmp     w11, #3
    b.ne    .Lhyp_chk_d230
    movz    w10, #0x7968
    movk    w10, #0x0028, lsl #16        /* NA140: V_DOME_INF = 2,652,520 (377mm) */
    b       .Lhyp_add_v
.Lhyp_chk_d230:
    cmp     w11, #4
    b.ne    .Lhyp_add_v
    movz    w10, #0xeb90
    movk    w10, #0x001d, lsl #16        /* D230:  V_DOME_INF = 1,960,784 (510mm) */
.Lhyp_add_v:
    add     w9, w9, w10                  /* w9 = V_H */
    movz    w11, #0x5e10
    movk    w11, #0x005f, lsl #16        /* 6,250,000 (MFD inv_d) */
    cmp     w9, w11
    b.lo    .Lhyp_lut_start
    movz    w8, #2994                    /* clamp to MFD knot */
    ret
.Lhyp_lut_start:
    adr     x10, af_lut_815mm
.Lhyp_lut_loop:
    ldr     w13, [x10, #12]              /* v1 */
    cmp     w9, w13
    b.ls    .Lhyp_lut_hit
    add     x10, x10, #8
    b       .Lhyp_lut_loop
.Lhyp_lut_hit:
    ldp     w8, w11, [x10]               /* w8 = p0, w11 = v0 */
    ldp     w12, w13, [x10, #8]          /* w12 = p1, w13 = v1 */
    sub     w9, w9, w11                  /* v - v0 */
    sub     w12, w12, w8                 /* dp = p1 - p0 */
    sub     w13, w13, w11                /* dv = v1 - v0 (> 0) */
    umull   x9, w9, w12                  /* (v - v0) * dp */
    add     x9, x9, x13, lsr #1          /* + dv / 2 (round) */
    udiv    x9, x9, x13
    add     w8, w8, w9                   /* POS_H */
    ret
.Lhyp_fail:
    mov     w8, wzr
    ret
    .size af_815_get_hyperfocal, . - af_815_get_hyperfocal


/* Tail branch from af_limit_get_bounds when FLENGTH != 15200.
 * Entry: w8 = limit_zone (1..3); mount==3 & lens_comm_ready already verified.
 * Preserves x0..x7 and x14..x30; clobbers ONLY x8..x13. */
    .balign 4
    .global af_limit_get_bounds_815
    .type af_limit_get_bounds_815, %function
af_limit_get_bounds_815:
    movz    x9, #0x1024
    movk    x9, #0x409c, lsl #16         /* &active_lens_id */
    ldr     w10, [x9]
    cmp     w10, #3                      /* bare 8-15mm only (TC=4 fails open) */
    b.ne    .Llim815_off
    add     x9, x9, #4                   /* &cal_word */
    ldar    x10, [x9]                    /* cal_word: w10 = pos_offset */
    lsr     x11, x10, #32                /* cal_state */
    cmp     w11, #3
    b.ne    .Llim815_off                 /* UNCALIBRATED -> fail-open */
    cmp     w8, #3
    b.eq    .Llim815_z3
    stp     x8, x10, [sp, #-0x20]!       /* save limit_zone, pos_offset, x30 */
    str     x30, [sp, #0x10]
    bl      af_815_get_hyperfocal        /* w8 = POS_H or 0 */
    ldr     x30, [sp, #0x10]
    ldp     x9, x10, [sp], #0x20         /* w9 = limit_zone, w10 = pos_offset */
    cbz     w8, .Llim815_off
    cmp     w9, #2
    b.ne    .Llim815_open_near
    /* Zone 2: Hyperfocal band = [POS_H - 40, POS_H + 40] */
    sub     w12, w8, #40
    add     w13, w8, #40
    add     w12, w12, w10
    add     w13, w13, w10
    mov     w8, #1
    ret
.Llim815_z3:
    /* Zone 3: Dome virtual infinity (HS140=849, NA140=842, D230=661), Near = open */
    movz    x9, #0x10a0
    movk    x9, #0x409c, lsl #16
    ldr     w9, [x9]                     /* uw_port */
    movz    w8, #849
    movz    w11, #842
    cmp     w9, #3
    csel    w8, w11, w8, eq
    movz    w11, #661
    cmp     w9, #4
    csel    w8, w11, w8, eq
.Llim815_open_near:
    add     w12, w8, w10
    movz    w13, #0xe100
    movk    w13, #0x05f5, lsl #16        /* +100,000,000 */
    mov     w8, #1
    ret
.Llim815_off:
    mov     w8, wzr
    ret
    .size af_limit_get_bounds_815, . - af_limit_get_bounds_815


/* Shared pure-leaf helper at 0x409C0E80.
 * Zero stack; clobbers ONLY x8..x11.
 * Returns w8 = 1, w10 = pos_offset when AF-S 60mm Micro (FTZ, FLENGTH=15200)
 * is calibrated (cal_state == 2) and limit_zone == 3 (MFD-0.33m); else w8 = 0. */
    .section .text.af_60mm_z3_offset, "ax", %progbits
    .balign 4
    .global af_60mm_z3_offset
    .type af_60mm_z3_offset, %function
af_60mm_z3_offset:
    movz    x9, #0x1020
    movk    x9, #0x409c, lsl #16
    ldar    w8, [x9]                     /* limit_zone */
    cmp     w8, #3
    b.ne    .Lz3_no
    ldr     w8, [x9, #4]                 /* active_lens_id (2 = 60mm FTZ) */
    cmp     w8, #2
    b.ne    .Lz3_no
    add     x9, x9, #8                   /* 0x409C1028 = &cal_word */
    ldar    x10, [x9]                    /* w10 = pos_offset */
    lsr     x11, x10, #32                /* cal_state */
    cmp     w11, #2
    b.ne    .Lz3_no
    movz    x9, #0x1f20
    movk    x9, #0x037d, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w9, [x9]                     /* live AF POS */
    sub     w9, w9, w10                  /* P_canon = POS - pos_offset */
    movz    w11, #4975                   /* p_mfd(5015) - 40 */
    cmp     w9, w11
    cset    w11, lt                      /* w11 = 1 (NEAR) if P_canon < 4975 */
    mov     w8, #1
    ret
.Lz3_no:
    mov     w8, wzr
    ret
    .size af_60mm_z3_offset, . - af_60mm_z3_offset


/* Hook from 0x40DCDF94 (preimage: tbz w2, #0, #0x40dcdfb8 = 22010036).
 * FTZ initial AF search direction selector: returns 0 = FAR, 1 = NEAR.
 * For 60mm Micro in Zone 3 (MFD-0.33m): NEAR (1) when P_canon < 4975,
 * else FAR (0) when within 40 steps of MFD to avoid hard-stop stall. */
    .section .text.af_limit_hook_search_dir, "ax", %progbits
    .balign 4
    .global af_limit_hook_search_dir
    .type af_limit_hook_search_dir, %function
af_limit_hook_search_dir:
    mov     x12, x30
    bl      af_60mm_z3_offset
    mov     x30, x12
    cbz     w8, .Lsdir_stock
    mov     w0, w11                      /* 1 = NEAR if < 4975, else 0 = FAR */
    ret
.Lsdir_stock:
    tbz     w2, #0, .Lsdir_far
    b       stock_search_dir_next
.Lsdir_far:
    b       stock_search_dir_tbz
    .size af_limit_hook_search_dir, . - af_limit_hook_search_dir


/* Hook from 0x40DD00F8 (preimage: cmp w0, #1 = 1f040071).
 * Filters invalid-defocus FAR-default bypass from 0x40E0DFE8 in 60mm Zone 3:
 * preserves valid PDAF hints (status <= 1 && defocus != 0x7fffffff), routes
 * blind/invalid defocus to 0x40DD0110 -> af_limit_hook_search_dir. */
    .section .text.af_limit_hook_dir_filter, "ax", %progbits
    .balign 4
    .global af_limit_hook_dir_filter
    .type af_limit_hook_dir_filter, %function
af_limit_hook_dir_filter:
    cmp     w0, #1
    b.ne    .Ldflt_fb
    bl      af_60mm_z3_offset
    cbz     w8, .Ldflt_use
    movz    x9, #0xbf50
    movk    x9, #0x037d, lsl #16
    movk    x9, #0x000a, lsl #32         /* 0x0A037DBF50 = live PDAF struct */
    ldr     w11, [x9, #0x1c]             /* defocus status */
    cmp     w11, #1
    b.hi    .Ldflt_fb
    ldr     w8, [x9]                     /* signed defocus */
    eor     w11, w8, #0x7fffffff
    cbz     w11, .Ldflt_fb
.Ldflt_use:
    b       stock_dir_filter_use
.Ldflt_fb:
    b       stock_dir_filter_fallback
    .size af_limit_hook_dir_filter, . - af_limit_hook_dir_filter


/* Hook from 0x40DD0CE4 (preimage: str wzr, [x19, #0x74] = 7f7600b9).
 * State 5 actual no-peak fail exit ([x19,#0x68d4] != 0): in AF-S
 * ([x21,#4]==1) with 60mm Zone 3 active, override the stock park target
 * [x19,#0x68fc] to P_park = 4865 (p_mfd - 150, ~0.19 m) before entering
 * stock synchronous park (State 0xb->0xc->0xd->0xe). */
    .section .text.af_limit_hook_fail_park, "ax", %progbits
    .balign 4
    .global af_limit_hook_fail_park
    .type af_limit_hook_fail_park, %function
af_limit_hook_fail_park:
    ldr     w9, [x21, #4]                /* 1 = AF-S, 2 = AF-C */
    cmp     w9, #1
    b.ne    .Lfpark_done
    bl      af_60mm_z3_offset
    cbz     w8, .Lfpark_done
    movz    w8, #4865                    /* P_park = 5015 - 150 (~0.19 m) */
    add     w8, w8, w10                  /* live POS_park */
    movz    w9, #0x68fc
    str     w8, [x19, x9]                /* override park target */
.Lfpark_done:
    str     wzr, [x19, #0x74]
    b       stock_fail_park_next
    .size af_limit_hook_fail_park, . - af_limit_hook_fail_park


/* Hook from 0x40DD41D0 (preimage: ldp w8, w9, [x27, #0x10] = 68274229).
 * State 5 FTZ endstop monitor: when any software limiter zone is active,
 * skip masking w24/w25 by (cur_pos == prev_pos) so soft walls register
 * while continuous CMD 5 is still moving. */
    .section .text.af_limit_hook_st5_es_mask, "ax", %progbits
    .balign 4
    .global af_limit_hook_st5_es_mask
    .type af_limit_hook_st5_es_mask, %function
af_limit_hook_st5_es_mask:
    bl      af_limit_get_bounds
    cbnz    w8, .Lst5_keep
    ldp     w8, w9, [x27, #0x10]
    b       stock_st5_es_mask_next
.Lst5_keep:
    b       stock_st5_es_mask_skip
    .size af_limit_hook_st5_es_mask, . - af_limit_hook_st5_es_mask


/* Hook from 0x40DD454C (preimage: ldrb w10, [x26, #0x2d0] = 4a434b39).
 * State 5 post-peak scan margin: gated on limiter-active (preserving live
 * w8/w9 in w14/w15 across af_limit_get_bounds). When travel-direction
 * endstop (w25 for FAR=0, w24 for NEAR=1) is hit, skip raw p_inf/p_mfd
 * early return and fall into 0x40DD45A8 to commit peak or stop. */
    .section .text.af_limit_hook_st5_margin, "ax", %progbits
    .balign 4
    .global af_limit_hook_st5_margin
    .type af_limit_hook_st5_margin, %function
af_limit_hook_st5_margin:
    mov     w14, w8
    mov     w15, w9
    bl      af_limit_get_bounds
    mov     w11, w8
    mov     w8, w14
    mov     w9, w15
    ldrb    w10, [x26, #0x2d0]
    cbz     w11, .Lmar_stock
    cmp     w10, #1
    csel    w11, w24, w25, eq
    b.hi    .Lmar_stock
    cbnz    w11, .Lmar_hit
.Lmar_stock:
    b       stock_st5_margin_next
.Lmar_hit:
    b       stock_st5_margin_stop
    .size af_limit_hook_st5_margin, . - af_limit_hook_st5_margin


/* Hook from 0x40DD49E0 (preimage: bl #0x40defe5c = 1f6d0094).
 * State 5 mid-scan endstop check: gated on limiter-active. When travel-
 * direction endstop (w25 for FAR=0, w24 for NEAR=1) is hit, bypass
 * cur_pos==prev_pos wait and jump to 0x40DD4A18 (CMD 10 immediate stop). */
    .section .text.af_limit_hook_st5_stop, "ax", %progbits
    .balign 4
    .global af_limit_hook_st5_stop
    .type af_limit_hook_st5_stop, %function
af_limit_hook_st5_stop:
    bl      af_limit_get_bounds
    cbz     w8, .Lstop_stock
    ldrb    w8, [x29, #0x2d0]
    cmp     w8, #1
    csel    w9, w24, w25, eq
    b.hi    .Lstop_stock
    cbnz    w9, .Lstop_hit
.Lstop_stock:
    bl      stock_defe5c
    b       stock_st5_stop_next
.Lstop_hit:
    b       stock_st5_stop_hit
    .size af_limit_hook_st5_stop, . - af_limit_hook_st5_stop


/* PDAF Real-Time Depth-of-Field Meter (keep_dist == 2: "DoF" mode).
 * Called from af_assist_hook_bar with x22 = HUD state (0x0A032CFC50),
 * x14 = state page (0x409C1000); x8..x15 & x30 saved by caller.
 * Reads live PDAF defocus in nm (0x0A037DBF50, valid when +0x1c == 0 and
 * defoc != 0x7fffffff; <0 = subject nearer, >0 = subject farther) and live
 * F-number N100 via af_get_live_n100.
 * Strict Z8 CoC c = 0.015 mm = 15,000 nm -> D_dof_nm = N100 * 150.
 * - In DoF (|defoc| <= D_dof_nm): bar_pos = 50 + (defoc * 25) / D_dof_nm (25..75)
 * - Out of DoF (|defoc| > D_dof_nm): snaps bar_pos to 1 (too near) or 100 (too far)
 * - dist_mm = clamp(round(|defoc| * 1000 / D_dof_nm), 10, 9990) so <=1.00m = IN DoF,
 *   >1.00m = OOF (floor 10 avoids Nikon's 0 -> infinity symbol).
 * Returns w8 = 1 if PDAF valid & HUD written, else w8 = 0 (fall back to Dist). */
    .section .text.af_pdaf_dof_meter, "ax", %progbits
    .balign 4
    .global af_pdaf_dof_meter
    .type af_pdaf_dof_meter, %function
af_pdaf_dof_meter:
    mov     x13, x30                     /* save return addr (af_get_live_n100 clobbers x9..x11 only) */
    movz    x9, #0xbf50
    movk    x9, #0x037d, lsl #16
    movk    x9, #0x000a, lsl #32         /* 0x0A037DBF50 = live PDAF struct */
    ldr     w8, [x9]                     /* w8 = signed defocus (nm) */
    ldr     w10, [x9, #0x1c]             /* validity status: 0=defoc, 1=in-focus, 3=invalid */
    cmp     w10, #2
    b.hs    .Ldof_fail
    eor     w10, w8, #0x7fffffff         /* invalid sentinel 0x7fffffff? */
    cbz     w10, .Ldof_fail
    bl      af_get_live_n100             /* w9 = N100 or 0 (clobbers x9..x11; w8 preserved) */
    cbz     w9, .Ldof_fail
    movz    w10, #150
    mul     w9, w9, w10                  /* w9 = D_dof_nm = N100 * 150 (max ~480,000) */
    cmp     w8, #0
    cneg    w10, w8, mi                  /* w10 = |defoc| */
    cmp     w10, w9
    b.hi    .Ldof_oof
    movz    w11, #25
    smull   x11, w8, w11                 /* defoc * 25 (signed 64-bit) */
    sxtw    x12, w9
    sdiv    x11, x11, x12                /* -25..+25 */
    add     w11, w11, #50                /* 25..75 */
    b       .Ldof_store_bar
.Ldof_oof:
    mov     w11, #1
    mov     w12, #100
    cmp     w8, #0
    csel    w11, w11, w12, lt            /* too near -> 1, too far -> 100 */
.Ldof_store_bar:
    str     w11, [x14, #0x1c]            /* last_bar */
    strb    w11, [x22, #0x2cf]           /* bar_pos */
.Ldof_fail:
    ret     x13
    .size af_pdaf_dof_meter, . - af_pdaf_dof_meter


/* =========================================================================
 * EXEC2 page (0x409C2000..0x409C2FFF): set_flags_impl + DoF 3-column HUD
 * ========================================================================= */
    .section .text.af_exec2, "ax", %progbits
    .balign 4
    .global af_assist_set_flags_impl
    .type af_assist_set_flags_impl, %function
af_assist_set_flags_impl:
    and     w0, w0, #1
    cmp     w1, #2
    csel    w1, wzr, w1, hi              /* keep_dist: 0=OFF, 1=Dist, 2=DoF */
    cmp     w2, #3
    csel    w2, wzr, w2, hi              /* limit_zone: 0..3 */
    cmp     w3, #4
    csel    w3, wzr, w3, hi              /* uw_port: 0=Air,1=Flat,2=HS140,3=NA140,4=D230 */
    cmp     w4, #3
    csel    w4, wzr, w4, hi              /* trap_mode: 0=OFF,1=ULTRA,2=STRICT,3=WIDE */
    movz    x9, #0x1000
    movk    x9, #0x409c, lsl #16
    add     x10, x9, #4
    stlr    w0, [x10]                    /* af_peaking */
    add     x10, x9, #8
    stlr    w1, [x10]                    /* keep_dist */
    add     x10, x9, #0x20
    stlr    w2, [x10]                    /* limit_zone */
    add     x10, x9, #0xa0
    stlr    w3, [x10]                    /* uw_port */
    add     x10, x9, #0x100
    stlr    w4, [x10]                    /* trap_mode */
    orr     x0, x0, x1, lsl #32
    stp     x0, x30, [sp, #-0x10]!
    bl      af_z50mc_sync_native_lim     /* immediately sync Z MC 50mm limiter DRAM */
    ldp     x0, x30, [sp], #0x10
    cbnz    w4, .Lset_flags_ret
    b       af_trap_force_unlock         /* immediately release virtual SW2 if OFF */
.Lset_flags_ret:
    ret
    .size af_assist_set_flags_impl, . - af_assist_set_flags_impl


/* Hook from 0x4041da98 (preimage: mov x3, sp = e3030091).
 * In DoF mode (keep_dist == 2) with metric distance (w19 == 8):
 *   - LEFT   (elem[8],  str_id=88): trimmed focus distance ("0.22m")
 *   - CENTER (elem[18], str_id=86): real DoF ("1.4mm"/"28mm"/"2.3m"/"INF")
 *     adjusted for selected UW Port (Air / Flat x1.34 / HS140 / NA140 / D230)
 *   - RIGHT  (elem[9],  str_id=87): magnification ("1:1.6" / "1:25") */
    .balign 4
    .global af_dof_hook_text
    .type af_dof_hook_text, %function
af_dof_hook_text:
    movz    x8, #0x1000
    movk    x8, #0x409c, lsl #16         /* x8 = DATA_PAGE */
    movz    x10, #0x7ba8
    movk    x10, #0x42ae, lsl #16
    ldr     x10, [x10]
    ldr     x10, [x10, #8]
    add     x10, x10, #0x280             /* x10 = &elem[8] */
    ldr     w9, [x8, #8]                 /* keep_dist */
    cmp     w9, #2
    b.ne    .Ltxt_stock
    cmp     w19, #8
    b.ne    .Ltxt_stock
    /* Left rect for elem[8], default-disable elem[9] (never touch elem[18]!) */
    ldp     x11, x12, [x8, #0x60]
    stur    x11, [x10, #0x04]
    stur    x12, [x10, #0x14]
    strb    wzr, [x10, #0x51]            /* elem[9].en = 0 */
    str     wzr, [x8, #0xa8]             /* dof_ok = 0 */
    str     wzr, [x8, #0xac]             /* mag_ok = 0 */
    ldr     w15, [x21, #0x31c]           /* w15 = dist_mm */
    cbz     w15, .Ltxt_trim
    cmn     w15, #1
    b.eq    .Ltxt_trim
    movz    x11, #0x84d4
    movk    x11, #0x03b9, lsl #16
    movk    x11, #0x000a, lsl #32
    ldr     w16, [x11]                   /* FLENGTH (1/256 mm) */
    lsr     w16, w16, #8                 /* w16 = f_mm */
    cbz     w16, .Ltxt_trim

    /* ---- 1. Compute R10 = 10/m and format RIGHT mag at 0x409C1040 ---- */
    movz    w11, #10
    umull   x9, w15, w11                 /* dist_mm * 10 */
    uxtw    x12, w16
    add     x9, x9, x12, lsr #1
    udiv    x9, x9, x12
    subs    w17, w9, #21                 /* w17 = R10 (saved for DoF calc) */
    cmp     w17, #10
    csel    w17, w11, w17, lt            /* clamp >= 10 (1:1.0) */
    movz    w12, #999
    cmp     w17, w12
    b.gt    .Ltxt_calc_dof               /* < 1:99 -> skip mag, still calc DoF */
    add     x13, x8, #0x40               /* 0x409C1040 = mag buffer */
    movz    w9, #0x3a31                  /* "1:" */
    strh    w9, [x13], #2
    mov     w9, w17
    cmp     w9, #99
    cset    w12, gt
    b.le    .Ltxt_mag_dig
    udiv    w9, w9, w11
.Ltxt_mag_dig:
    udiv    w1, w9, w11                  /* tens */
    msub    w2, w1, w11, w9              /* ones */
    add     w1, w1, #0x30
    strb    w1, [x13], #1
    cbnz    w12, .Ltxt_mag_one
    mov     w1, #0x2e                    /* '.' */
    strb    w1, [x13], #1
.Ltxt_mag_one:
    add     w2, w2, #0x30
    strb    w2, [x13], #1
    strb    wzr, [x13]
    mov     w1, #1
    str     w1, [x8, #0xac]              /* mag_ok = 1 */

    /* ---- 2. Compute real DoF (in 0.1 mm) per uw_port & format at 0x409C1050 ---- */
.Ltxt_calc_dof:
    bl      af_get_live_n100             /* w9 = N100 or 0 (clobbers x9..x11 only) */
    cbz     w9, .Ltxt_push
    mov     w12, w9                      /* w12 = N100 */
    ldr     w11, [x8, #0xa0]             /* w11 = uw_port (0..4) */
    cmp     w11, #2
    b.hs    .Ldof_dome

    /* Air (0) or Flat Port (1): hyperfocal check dist*15*N100 >= f*f*100000 */
    mov     w9, #15
    umull   x9, w15, w9
    uxtw    x0, w12
    mul     x9, x9, x0                   /* dist_mm * 15 * N100 */
    umull   x0, w16, w16                 /* f_mm^2 */
    movz    w1, #0x86a0
    movk    w1, #0x0001, lsl #16         /* 100,000 */
    mul     x0, x0, x1
    cmp     x9, x0
    b.hs    .Ldof_fmt_inf
    movz    w9, #300                     /* Air:  2*c = 0.0300 mm */
    movz    w0, #402                     /* Flat: 2*c*1.34 = 0.0402 mm */
    cmp     w11, #1
    csel    w9, w0, w9, eq
    umull   x9, w9, w12                  /* k * N100 */
    uxtw    x0, w17                      /* R10 */
    add     x1, x0, #10                  /* R10 + 10 */
    mul     x0, x0, x1
    mul     x9, x9, x0                   /* k * N100 * R10 * (R10 + 10) */
    movz    w0, #0xa120
    movk    w0, #0x0007, lsl #16         /* 500,000 */
    add     x9, x9, x0
    lsl     x0, x0, #1                   /* 1,000,000 */
    udiv    x9, x9, x0                   /* x9 = dof100 (0.01 mm) */
    b       .Ldof_fmt_val

    /* Dome Port: 2=HS140(201,172,2680965), 3=NA140(206,171,2652520), 4=D230(338,172,1960784) */
.Ldof_dome:
    sub     w11, w11, #2                 /* 0, 1, 2 */
    adr     x0, .Ldome_tbl
    add     x1, x11, x11, lsl #1         /* idx * 3 */
    add     x0, x0, x1, lsl #2           /* idx * 12 bytes */
    ldr     w1, [x0]                     /* w1 = v_inf_mm */
    ldr     w2, [x0, #4]                 /* w2 = d_sv_mm */
    ldr     w3, [x0, #8]                 /* w3 = V_inf (1e9/mm) */
    /* inv_D = 1e9 / dist_mm; dV = (150000 * N100) / (f_mm * f_mm) */
    movz    w0, #0xca00
    movk    w0, #0x3b9a, lsl #16         /* 1,000,000,000 */
    uxtw    x4, w15
    udiv    x4, x0, x4                   /* x4 = inv_D */
    movz    w5, #0x49f0
    movk    w5, #0x0002, lsl #16         /* 150,000 */
    umull   x5, w5, w12                  /* 150,000 * N100 */
    umull   x6, w16, w16                 /* f_mm^2 */
    udiv    x5, x5, x6                   /* x5 = dV */
    subs    x6, x4, x5                   /* x6 = inv_far */
    b.le    .Ldof_fmt_inf
    uxtw    x7, w3                       /* V_inf */
    cmp     x6, x7
    b.ls    .Ldof_fmt_inf                /* far DoF >= dome inf -> INF */
    udiv    x6, x0, x6                   /* x6 = D_far */
    add     x7, x4, x5                   /* inv_near */
    udiv    x7, x0, x7                   /* x7 = D_near */
    uxtw    x2, w2                       /* d_sv */
    subs    x6, x6, x2                   /* x6 = v_far */
    b.le    .Ldof_fmt_inf
    subs    x7, x7, x2                   /* x7 = v_near */
    b.le    .Ldof_fmt_inf
    uxtw    x1, w1                       /* v_inf */
    subs    x4, x1, x6                   /* v_inf - v_far */
    b.le    .Ldof_fmt_inf
    subs    x5, x1, x7                   /* v_inf - v_near */
    b.le    .Ldof_fmt_inf
    /* sw_100 = (134 * v * v_inf) / (v_inf - v) -> exact 0.01 mm */
    movz    x0, #134
    mul     x6, x6, x1
    mul     x6, x6, x0
    udiv    x6, x6, x4                   /* sw_far_100 */
    mul     x7, x7, x1
    mul     x7, x7, x0
    udiv    x7, x7, x5                   /* sw_near_100 */
    subs    x9, x6, x7                   /* x9 = dof100 (0.01 mm) */
    b.le    .Ldof_fmt_inf

    /* 3-significant-digit auto-format from dof100 (0.01 mm):
     *   <1000      -> X.XXmm  (dot=1, "mm")
     *   1000..9999 -> XX.Xmm  (dot=2, "mm")
     *   10k..99.9k -> XXXmm   (dot=0, "mm")
     *   100k..999k -> X.XXm   (dot=1, "m")
     *   >=1,000,000 -> INF */
.Ldof_fmt_val:
    add     x13, x8, #0x50               /* 0x409C1050 = DoF buffer */
    movz    x0, #0x4240
    movk    x0, #0x000f, lsl #16         /* 1,000,000 = 10.0m */
    cmp     x9, x0
    b.hs    .Ldof_fmt_inf
    mov     w11, #10
    mov     w5, #1                       /* w5 = suffix_mm (1="mm", 0="m") */
    cmp     x9, #1000
    b.hs    .Ldof_r2
    cmp     x9, #1
    mov     w0, #1
    csel    x9, x0, x9, lo               /* floor 0.01mm */
    mov     w4, #1                       /* dot after d0 -> X.XXmm */
    b       .Ldof_emit3
.Ldof_r2:
    movz    w0, #10000
    cmp     x9, x0
    b.hs    .Ldof_r3
    add     x9, x9, #5
    udiv    w9, w9, w11                  /* 100..999 -> XX.Xmm */
    mov     w4, #2                       /* dot after d1 */
    b       .Ldof_emit3
.Ldof_r3:
    movz    w0, #0x86a0
    movk    w0, #0x0001, lsl #16         /* 100,000 */
    cmp     x9, x0
    b.hs    .Ldof_r4
    add     x9, x9, #50
    mov     w0, #100
    udiv    w9, w9, w0                   /* 100..999 -> XXXmm */
    mov     w4, wzr                      /* no dot */
    b       .Ldof_emit3
.Ldof_r4:
    add     x9, x9, #500
    movz    w0, #1000
    udiv    w9, w9, w0                   /* 100..999 -> X.XXm */
    mov     w4, #1                       /* dot after d0 */
    mov     w5, wzr                      /* suffix = "m" */
.Ldof_emit3:
    mov     w0, #100
    udiv    w1, w9, w0                   /* d0 */
    msub    w9, w1, w0, w9
    udiv    w2, w9, w11                  /* d1 */
    msub    w3, w2, w11, w9              /* d2 */
    add     w1, w1, #0x30
    strb    w1, [x13], #1
    cmp     w4, #1
    b.ne    .Ldof_d1
    mov     w0, #0x2e                    /* '.' */
    strb    w0, [x13], #1
.Ldof_d1:
    add     w2, w2, #0x30
    strb    w2, [x13], #1
    cmp     w4, #2
    b.ne    .Ldof_d2
    mov     w0, #0x2e                    /* '.' */
    strb    w0, [x13], #1
.Ldof_d2:
    add     w3, w3, #0x30
    strb    w3, [x13], #1
    cbz     w5, .Ldof_suf_m
    movz    w0, #0x6d6d                  /* "mm" */
    strh    w0, [x13], #2
    b       .Ldof_nul
.Ldof_suf_m:
    mov     w0, #0x6d                    /* 'm' */
    strb    w0, [x13], #1
.Ldof_nul:
    strb    wzr, [x13]
    b       .Ldof_mark_ok
.Ldof_fmt_inf:
    add     x13, x8, #0x50
    movz    w0, #0x4e49                  /* "IN" */
    strh    w0, [x13], #2
    mov     w0, #0x46                    /* 'F' */
    strb    w0, [x13], #1
    strb    wzr, [x13]
.Ldof_mark_ok:
    mov     w0, #1
    str     w0, [x8, #0xa8]              /* dof_ok = 1 */

    /* ---- 3. Combine DoF + dynamic centering spaces + mag into 0x409C10B0 ---- */
.Ltxt_push:
    ldr     w0, [x8, #0xa8]              /* dof_ok */
    ldr     w1, [x8, #0xac]              /* mag_ok */
    ldr     w15, [x8, #0x10c]            /* trap_state: 0=off, 1=ARMED, 2=FIRE */
    orr     w2, w0, w1
    orr     w2, w2, w15
    cbz     w2, .Ltxt_restore_regs
    add     x3, x8, #0xb0                /* combined string buffer @ 0x409C10B0 */
    mov     x13, x3
    mov     w4, wzr                      /* w4 = L_d (prefix + DoF strlen) */
    cbz     w15, .Ltxt_chk_dof
    cmp     w15, #2
    b.eq    .Ltxt_tag_fire
    movz    w12, #0x5254                 /* "TR" */
    strh    w12, [x13], #2
    mov     w12, #0x50                   /* 'P' */
    strb    w12, [x13], #1
    b       .Ltxt_tag_sp
.Ltxt_tag_fire:
    movz    w12, #0x4946                 /* "FI" */
    strh    w12, [x13], #2
    mov     w12, #0x52                   /* 'R' */
    strb    w12, [x13], #1
.Ltxt_tag_sp:
    add     w4, w4, #3
    orr     w2, w0, w1
    cbz     w2, .Ltxt_cmb_nul
    mov     w12, #0x20                   /* ' ' */
    strb    w12, [x13], #1
    add     w4, w4, #1
.Ltxt_chk_dof:
    cbz     w0, .Ltxt_cmb_mag
    add     x11, x8, #0x50               /* copy DoF string */
.Ltxt_cp_dof:
    ldrb    w12, [x11], #1
    cbz     w12, .Ltxt_cmb_sep
    strb    w12, [x13], #1
    add     w4, w4, #1
    b       .Ltxt_cp_dof
.Ltxt_cmb_sep:
    cbz     w1, .Ltxt_cmb_nul
    /* Measure L_m (mag strlen) and pad N_sp = max(2, 16 - L_m - (L_d >> 1)) spaces */
    add     x11, x8, #0x40
    mov     w5, wzr
.Ltxt_len_m:
    ldrb    w12, [x11], #1
    cbz     w12, .Ltxt_pad
    add     w5, w5, #1
    b       .Ltxt_len_m
.Ltxt_pad:
    /* Verified from live EVF/LCD dump: bar cx..right = 126px (EVF) / 194px (LCD)
     * ≈ 18 space widths; 1 char ≈ 1.75 spaces -> N_sp = 18 - (7*L_m)/4 - L_d.
     * Example: "0.66mm" (6) + "1:1.0" (5) -> 4 spaces -> DoF center = 362 vs 360! */
    mov     w12, #7
    mul     w5, w5, w12
    lsr     w5, w5, #2                   /* (7 * L_m) / 4 */
    mov     w12, #18
    sub     w12, w12, w5
    sub     w12, w12, w4                 /* 18 - 1.75*L_m - L_d */
    cmp     w12, #2
    mov     w5, #2
    csel    w12, w5, w12, lt
    mov     w5, #0x20                    /* ' ' */
.Ltxt_sp_loop:
    strb    w5, [x13], #1
    subs    w12, w12, #1
    b.ne    .Ltxt_sp_loop
.Ltxt_cmb_mag:
    cbz     w1, .Ltxt_cmb_nul
    add     x11, x8, #0x40               /* copy mag string */
.Ltxt_cp_mag:
    ldrb    w12, [x11], #1
    cbz     w12, .Ltxt_cmb_nul
    strb    w12, [x13], #1
    b       .Ltxt_cp_mag
.Ltxt_cmb_nul:
    strb    wzr, [x13]
    movz    x10, #0x7ba8
    movk    x10, #0x42ae, lsl #16        /* reload &elem[8] */
    ldr     x10, [x10]
    ldr     x10, [x10, #8]
    add     x10, x10, #0x280
    /* If mag_ok == 0 (DoF only, e.g. INF), use stock center rect; else wide right-aligned rect */
    cbz     w1, .Ltxt_center_only
    ldp     x11, x12, [x8, #0x70]
    b       .Ltxt_set_e9
.Ltxt_center_only:
    ldp     x11, x12, [x8, #0x80]
.Ltxt_set_e9:
    stur    x11, [x10, #0x54]
    stur    x12, [x10, #0x64]
    mov     w11, #86                     /* verified non-NULL str_id = 86 */
    str     w11, [x10, #0x6c]
    mov     w11, #1
    strb    w11, [x10, #0x51]            /* elem[9].en = 1 */
    mov     w0, #0x1b
    mov     w1, #0x41
    mov     w2, #9
    mov     w4, #0x38
    bl      stock_set_hud_text
.Ltxt_restore_regs:
    mov     w0, #0x1b
    mov     w1, #0x41
.Ltxt_trim:
    mov     x3, sp
.Ltxt_sp:
    ldrb    w15, [x3]
    cmp     w15, #0x20
    b.ne    .Ltxt_out
    add     x3, x3, #1
    b       .Ltxt_sp
.Ltxt_stock:
    ldp     x11, x12, [x8, #0x80]        /* Stock elem[8] center EVF, LCD */
    stur    x11, [x10, #0x04]
    stur    x12, [x10, #0x14]
    strb    wzr, [x10, #0x51]            /* elem[9].en = 0 */
    mov     x3, sp
.Ltxt_out:
    b       stock_dof_text_next
    .balign 4
.Ldome_tbl:
    .word   201, 172, 2680965            /* 2: HS140 (R=68.5, D_inf=373) */
    .word   206, 171, 2652520            /* 3: NA140 (R=70.0, D_inf=377) */
    .word   338, 172, 1960784            /* 4: D230  (R=115.0, D_inf=510) */
    .size af_dof_hook_text, . - af_dof_hook_text


/* Hook from 0x403250c4 (preimage: ldrb w8, [x8, #0x2c] = 08b14039).
 * In DoF mode (keep_dist == 2), converts the filled Focus Distance progress
 * bar rects (EVF 7875/7876, LCD 7889/7890) into a crisp vertical cursor
 * (8px outer black outline + 4px centered white indicator) so the Style C
 * red/green/amber striped track stays 100% visible underneath. */
    .section .text.af_dof_hook_cursor, "ax", %progbits
    .balign 4
    .global af_dof_hook_cursor
    .type af_dof_hook_cursor, %function
af_dof_hook_cursor:
    ldrb    w8, [x8, #0x2c]
    movz    x13, #0x1008
    movk    x13, #0x409c, lsl #16
    ldr     w13, [x13]                   /* keep_dist */
    cmp     w13, #2
    b.ne    .Lcur_done
    ldr     w13, [x19]                   /* widget ID */
    movz    w14, #7875
    sub     w14, w13, w14                /* EVF: 0=7875(outer), 1=7876(inner) */
    cmp     w14, #1
    b.ls    .Lcur_hit
    sub     w14, w14, #14                /* LCD: 0=7889(outer), 1=7890(inner) */
    cmp     w14, #1
    b.hi    .Lcur_done
.Lcur_hit:
    mov     w13, #8
    mov     w15, #4
    cmp     w14, #0
    csel    w13, w13, w15, eq            /* 8px black outline / 4px white core */
    sub     w14, w11, w13                /* cand_x0 = x1 - width */
    cmp     w14, w9
    b.ge    .Lcur_set_x0
    add     w11, w9, w13                 /* left edge: keep full cursor width */
    b       .Lcur_done
.Lcur_set_x0:
    mov     w9, w14
.Lcur_done:
    b       stock_dof_cursor_next
    .size af_dof_hook_cursor, . - af_dof_hook_cursor


/* =========================================================================
 * EXEC3 page (0x409C3000..0x409C3FFF): Optical Trap Focus v2 (zero motor write)
 * =========================================================================
 * Runtime state on DATA_PAGE (0x409C1000):
 *   +0x100: uint32_t trap_mode     (0=OFF, 1=ULTRA ±10um*F, 2=STRICT ±15um*F, 3=WIDE ±25um*F)
 *   +0x104: uint32_t trap_sw2_held (0=released, 1=holding virtual SW2 source 0x40)
 *   +0x108: uint32_t trap_fire_cnt (0->1 virtual SW2 fire transitions)
 *   +0x10c: uint32_t trap_state    (0=OFF/IDLE, 1=ARMED, 2=FIRE)
 *   +0x110: uint32_t trap_sw2_raw  (latest 32-bit read of DRAM 0x0A03228438 KeyState.sw0_curr)
 *
 * Trigger model (zero physical shutter blocking):
 *   In MF mode + still photo pipeline with Trap Focus enabled, holding AF-ON
 *   (or AF-ON_VPOS; bits 20-21 = 0x00300000 in DRAM KeyState.sw0_curr at 0x0A03228438)
 *   arms the trap. When live PDAF |defocus| <= D_thr, af_trap_lv_tick posts
 *   async virtual SW2 ON via stock_sw2_async(0x40FB875C, 1) to the shutter
 *   worker queue (0x40FD5680 -> 0x40FB87A0 -> stock_sw2_on/off on the worker
 *   thread), and posts stock_sw2_async(0) when focus leaves D_thr or AF-ON is
 *   released. Never calls stock_sw2_on/off directly on the LV OSD thread. */
    .section .text.af_exec3, "ax", %progbits
    .balign 4
    .global af_trap_lv_tick
    .type af_trap_lv_tick, %function
af_trap_lv_tick:
    movz    x8, #0x1000
    movk    x8, #0x409c, lsl #16         /* x8 = DATA_PAGE */
    /* Always sample debounced SW0 current level from DRAM 0x0A03228438 */
    movz    x9, #0x8438
    movk    x9, #0x0322, lsl #16
    movk    x9, #0x000a, lsl #32         /* x9 = 0x0A03228438 (KeyState.sw0_curr) */
    ldr     w10, [x9]                    /* live SW0 bitmask (active-high) */
    str     w10, [x8, #0x110]            /* trap_sw2_raw */
    ldr     w9, [x8, #0x100]             /* trap_mode */
    ldr     w10, [x8, #0x104]            /* trap_sw2_held */
    orr     w11, w9, w10
    cbnz    w11, .Ltick_active
    str     wzr, [x8, #0x10c]            /* trap_state = 0 */
    ret
.Ltick_active:
    sub     sp, sp, #0xe0
    stp     x0, x1, [sp, #0x00]
    stp     x2, x3, [sp, #0x10]
    stp     x4, x5, [sp, #0x20]
    stp     x6, x7, [sp, #0x30]
    stp     x16, x17, [sp, #0x40]
    stp     x18, x30, [sp, #0x50]
    stp     q0, q1, [sp, #0x60]
    stp     q2, q3, [sp, #0x80]
    stp     q4, q5, [sp, #0xa0]
    stp     q6, q7, [sp, #0xc0]
    bl      af_trap_eval                 /* w0: 0=IDLE/OFF, 1=FIRE, 2=ARMED */
    movz    x8, #0x1000
    movk    x8, #0x409c, lsl #16
    cmp     w0, #1
    b.eq    .Ltick_fire
    /* w0 == 0 (IDLE/OFF) or w0 == 2 (ARMED): set trap_state = (w0 == 2 ? 1 : 0) */
    cmp     w0, #2
    cset    w9, eq
    str     w9, [x8, #0x10c]
    bl      af_trap_clear_held           /* w11 = old trap_sw2_held; preserves x8 */
    cbz     w11, .Ltick_done
    mov     w0, wzr
    bl      stock_sw2_async              /* 0x40FB875C(0): async SW2 OFF on worker thread */
    b       .Ltick_done
.Ltick_fire:
    add     x9, x8, #0x104               /* &trap_sw2_held */
    mov     w11, #1
.Ltick_fire_acq:
    ldaxr   w10, [x9]
    cbnz    w10, .Ltick_fire_already
    stlxr   w12, w11, [x9]
    cbnz    w12, .Ltick_fire_acq
    dmb     ish
    add     x9, x8, #0x100               /* &trap_mode */
    ldar    w10, [x9]
    cbz     w10, .Ltick_fire_abort
    mov     w10, #2
    str     w10, [x8, #0x10c]            /* trap_state = 2 (FIRE) */
    ldr     w10, [x8, #0x108]
    add     w10, w10, #1
    str     w10, [x8, #0x108]            /* trap_fire_cnt++ */
    mov     w0, #1
    bl      stock_sw2_async              /* 0x40FB875C(1): async SW2 ON on worker thread */
    /* Re-check trap_mode in case UI turned it OFF concurrently */
    movz    x8, #0x1000
    movk    x8, #0x409c, lsl #16
    add     x9, x8, #0x100
    ldar    w10, [x9]
    cbnz    w10, .Ltick_done
    str     wzr, [x8, #0x10c]
    bl      af_trap_clear_held
    cbz     w11, .Ltick_done
    mov     w0, wzr
    bl      stock_sw2_async
    b       .Ltick_done
.Ltick_fire_already:
    clrex
    mov     w10, #2
    str     w10, [x8, #0x10c]            /* trap_state = 2 (FIRE) */
    b       .Ltick_done
.Ltick_fire_abort:
    str     wzr, [x8, #0x10c]
    bl      af_trap_clear_held
.Ltick_done:
    ldp     q6, q7, [sp, #0xc0]
    ldp     q4, q5, [sp, #0xa0]
    ldp     q2, q3, [sp, #0x80]
    ldp     q0, q1, [sp, #0x60]
    ldp     x18, x30, [sp, #0x50]
    ldp     x16, x17, [sp, #0x40]
    ldp     x6, x7, [sp, #0x30]
    ldp     x4, x5, [sp, #0x20]
    ldp     x2, x3, [sp, #0x10]
    ldp     x0, x1, [sp, #0x00]
    add     sp, sp, #0xe0
    ret
    .size af_trap_lv_tick, . - af_trap_lv_tick


/* Pure evaluator: returns w0 = 0 (IDLE/OFF), 1 (FIRE), 2 (ARMED).
 * Clobbers ONLY x0, x8..x12 (saves x30 in x12 across af_get_live_n100). */
    .balign 4
    .global af_trap_eval
    .type af_trap_eval, %function
af_trap_eval:
    mov     x12, x30
    movz    x8, #0x1100
    movk    x8, #0x409c, lsl #16         /* &trap_mode */
    ldar    w0, [x8]
    cbz     w0, .Lte_off
    cmp     w0, #3
    b.hi    .Lte_off
    /* Check AF-ON / AF-ON_VPOS in freshly sampled trap_sw2_raw (+0x110) */
    ldr     w10, [x8, #0x10]             /* 0x409C1110 = trap_sw2_raw */
    tst     w10, #0x00300000             /* bit 21 (AF-ON) | bit 20 (AF-ON_VPOS) */
    b.eq    .Lte_off
    /* Still photo pipeline only (0x0A03BD0628 == 0; excludes Movie=1, HSFC=2) */
    movz    x8, #0x0628
    movk    x8, #0x03bd, lsl #16
    movk    x8, #0x000a, lsl #32
    ldr     w9, [x8]
    cbnz    w9, .Lte_off
    /* MF mode only (0x0A03D4849C == 0; 1=AF-S, 2=AF-C) */
    movz    x8, #0x849c
    movk    x8, #0x03d4, lsl #16
    movk    x8, #0x000a, lsl #32
    ldr     w9, [x8]
    cbnz    w9, .Lte_off
    /* Save trap_mode in w8, read live PDAF defocus at 0x0A037DBF50 */
    mov     w8, w0
    movz    x9, #0xbf50
    movk    x9, #0x037d, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w0, [x9]                     /* signed defocus (nm) */
    ldr     w10, [x9, #0x1c]             /* validity: 0=defoc, 1=in-focus, 3=invalid */
    cmp     w10, #2
    b.hs    .Lte_armed
    eor     w10, w0, #0x7fffffff
    cbz     w10, .Lte_armed
    /* Get live F-number N100 (clobbers ONLY x9..x11; preserves w0, w8, x12) */
    bl      af_get_live_n100             /* w9 = N100 or 0 */
    cbz     w9, .Lte_armed
    /* Select tolerance coeff: 1=100 (±10um*F), 2=150 (±15um*F), 3=250 (±25um*F) */
    mov     w10, #100
    mov     w11, #150
    cmp     w8, #2
    csel    w10, w11, w10, eq
    mov     w11, #250
    cmp     w8, #3
    csel    w10, w11, w10, eq
    mul     w9, w9, w10                  /* D_thr_nm = N100 * coeff */
    cmp     w0, #0
    cneg    w10, w0, mi                  /* |defocus| */
    cmp     w10, w9
    b.hi    .Lte_armed
    mov     w0, #1                       /* FIRE / IN FOCUS */
    ret     x12
.Lte_armed:
    mov     w0, #2                       /* ARMED / OUT OF FOCUS */
    ret     x12
.Lte_off:
    mov     w0, wzr                      /* IDLE / OFF */
    ret     x12
    .size af_trap_eval, . - af_trap_eval


/* Tail-called by af_assist_set_flags_impl when trap_mode is set to 0 (OFF).
 * Preserves x0 return value and immediately releases virtual SW2 if held. */
    .balign 4
    .global af_trap_force_unlock
    .type af_trap_force_unlock, %function
af_trap_force_unlock:
    dmb     ish                          /* order trap_mode = 0 stlr before trap_sw2_held read */
    movz    x9, #0x1000
    movk    x9, #0x409c, lsl #16
    str     wzr, [x9, #0x10c]            /* trap_state = 0 */
    add     x10, x9, #0x104
.Lfu_clr_loop:
    ldaxr   w11, [x10]
    cbz     w11, .Lfu_clr_zero
    stlxr   w12, wzr, [x10]
    cbnz    w12, .Lfu_clr_loop
    sub     sp, sp, #0x10
    stp     x0, x30, [sp]
    mov     w0, wzr
    bl      stock_sw2_async
    ldp     x0, x30, [sp]
    add     sp, sp, #0x10
    ret
.Lfu_clr_zero:
    clrex
    ret
    .size af_trap_force_unlock, . - af_trap_force_unlock


/* Atomically swap trap_sw2_held (0x409C1104) to 0.
 * Returns previous value in w11. Clobbers ONLY x10..x12. */
    .balign 4
    .global af_trap_clear_held
    .type af_trap_clear_held, %function
af_trap_clear_held:
    movz    x10, #0x1104
    movk    x10, #0x409c, lsl #16
.Lch_loop:
    ldaxr   w11, [x10]
    cbz     w11, .Lch_zero
    stlxr   w12, wzr, [x10]
    cbnz    w12, .Lch_loop
    ret
.Lch_zero:
    clrex
    ret
    .size af_trap_clear_held, . - af_trap_clear_held


/* =========================================================================
 * SLOT3 / .text.af_z50mc_lim: NIKKOR Z MC 50mm f/2.8 software focus limiter
 * =========================================================================
 * Runtime state on DATA_PAGE (0x409C1000):
 *   +0x20: uint32_t limit_zone       (0=OFF, 1=0.16-0.25, 2=0.20-0.50, 3=0.30-Inf)
 *   +0x24: uint32_t active_lens_id   (5 = NIKKOR Z MC 50mm f/2.8)
 *   +0xa4: uint32_t z50_lim_applied  (1 when native Z limiter DRAM was written by us)
 *
 * Native Z-mount limiter DRAM struct:
 *   0x0A037D16D0: uint8_t enable
 *   0x0A037D16D4: int32_t min_pos
 *   0x0A037D16D8: int32_t max_pos
 */
    .section .text.af_z50mc_lim, "ax", %progbits
    .balign 4
    .global af_z50mc_detect
    .type af_z50mc_detect, %function
af_z50mc_detect:
    movz    x9, #0x58e0
    movk    x9, #0x045a, lsl #16
    movk    x9, #0x000a, lsl #32
    ldr     w8, [x9]                     /* mount_type: 1 = Z-mount */
    cmp     w8, #1
    b.ne    .Lz50_det_no
    ldrb    w8, [x9, #0xa4]              /* 0x0A045A5984 = lens_comm_ready */
    cbz     w8, .Lz50_det_no
    movz    x9, #0x70c4
    movk    x9, #0x045b, lsl #16
    movk    x9, #0x000a, lsl #32         /* 0x0A045B70C4 = Z lens info buffer idx */
    ldr     w10, [x9]
    and     w10, w10, #1
    movz    x9, #0xb176                  /* 0x0A045BB100 + 0x76 (118) */
    movk    x9, #0x045b, lsl #16
    movk    x9, #0x000a, lsl #32
    cbz     w10, .Lz50_det_cmp
    movz    x10, #0x51e3
    add     x9, x9, x10                  /* buf[1] + 0x76 */
.Lz50_det_cmp:
    adr     x10, .Lz50_name_str
.Lz50_det_loop:
    ldrb    w8, [x9], #1
    ldrb    w11, [x10], #1
    cmp     w8, w11
    b.ne    .Lz50_det_no
    cbnz    w11, .Lz50_det_loop
    mov     w8, #5
    ret
.Lz50_det_no:
    mov     w8, wzr
    ret
.Lz50_name_str:
    .asciz  "NIKKOR Z MC 50mm f/2.8"
    .balign 4
    .size af_z50mc_detect, . - af_z50mc_detect


/* Pure leaf, zero stack, clobbers x8..x13 only.
 * Returns w8 = 1 + (w12=min_pos, w13=max_pos) when active_lens_id == 5
 * and 1 <= limit_zone <= 3; else w8 = 0. */
    .balign 4
    .global af_z50mc_get_bounds
    .type af_z50mc_get_bounds, %function
af_z50mc_get_bounds:
    movz    x9, #0x1020
    movk    x9, #0x409c, lsl #16
    ldar    w8, [x9]                     /* limit_zone */
    cbz     w8, .Lz50_bnd_off
    cmp     w8, #3
    b.hi    .Lz50_bnd_off
    ldr     w10, [x9, #4]                /* active_lens_id */
    cmp     w10, #5
    b.ne    .Lz50_bnd_off
    adr     x9, .Lz50_lut
    add     x9, x9, x8, lsl #3
    ldp     w12, w13, [x9]               /* w12 = min_pos, w13 = max_pos */
    mov     w8, #1
    ret
.Lz50_bnd_off:
    mov     w8, wzr
    ret
    .balign 8
.Lz50_lut:
    .word   0,     0                     /* 0: OFF */
    .word   3325,  10795                 /* 1: 0.16-0.25 (0.25m..0.16m MFD) */
    .word   1219,  4665                  /* 2: 0.20-0.50 (0.50m..0.20m) */
    .word   -227,  2462                  /* 3: 0.30-Inf  (Inf..0.30m) */
    .size af_z50mc_get_bounds, . - af_z50mc_get_bounds


/* Synchronize native Z-mount focus limiter DRAM (0x0A037D16D0..D8).
 * Preserves x30, x0..x7, x14..x29; clobbers ONLY x8..x13. */
    .balign 4
    .global af_z50mc_sync_native_lim
    .type af_z50mc_sync_native_lim, %function
af_z50mc_sync_native_lim:
    str     x30, [sp, #-0x10]!
    bl      af_z50mc_get_bounds
    ldr     x30, [sp], #0x10
    movz    x9, #0x10a4
    movk    x9, #0x409c, lsl #16         /* &z50_lim_applied */
    movz    x10, #0x16d0
    movk    x10, #0x037d, lsl #16
    movk    x10, #0x000a, lsl #32        /* 0x0A037D16D0 */
    cbz     w8, .Lz50_sync_off
    stp     w12, w13, [x10, #4]          /* [16D4]=min_pos, [16D8]=max_pos */
    dmb     ishst
    mov     w11, #1
    strb    w11, [x10]                   /* [16D0]=1 */
    str     w11, [x9]                    /* z50_lim_applied=1 */
    ret
.Lz50_sync_off:
    ldr     w11, [x9]                    /* z50_lim_applied */
    cbz     w11, .Lz50_sync_ret
    strb    wzr, [x10]                   /* [16D0]=0 */
    stp     wzr, wzr, [x10, #4]          /* [16D4]=0, [16D8]=0 */
    dmb     ishst
    str     wzr, [x9]                    /* z50_lim_applied=0 */
.Lz50_sync_ret:
    ret
    .size af_z50mc_sync_native_lim, . - af_z50mc_sync_native_lim


/* Hook A from 0x40DD5F70 (preimage: stp x21, x20, [sp, #-32]! = f553bea9).
 * Live inputs: w0 = enable, w1 = min_pos, w2 = max_pos; x30 is live. */
    .balign 4
    .global af_limit_hook_z50_set
    .type af_limit_hook_z50_set, %function
af_limit_hook_z50_set:
    mov     x15, x30
    bl      af_z50mc_get_bounds
    mov     x30, x15
    cbz     w8, .Lz50_set_done
    cbnz    w0, .Lz50_set_clamp
    mov     w0, #1
    mov     w1, w12
    mov     w2, w13
    b       .Lz50_set_done
.Lz50_set_clamp:
    cmp     w1, w12
    csel    w1, w12, w1, lt
    cmp     w2, w13
    csel    w2, w13, w2, gt
    cmp     w1, w2
    csel    w1, w12, w1, gt
    csel    w2, w13, w2, gt
.Lz50_set_done:
    stp     x21, x20, [sp, #-32]!
    b       stock_z50_lim_set_next
    .size af_limit_hook_z50_set, . - af_limit_hook_z50_set


/* Hook B from 0x40DEEC38 (preimage: ldr w2, [x20, #36] = 822640b9).
 * Live: x20 = cmd struct, x8 (partial 0x029ea210), x1, x30. */
    .balign 4
    .global af_limit_hook_z50_drive
    .type af_limit_hook_z50_drive, %function
af_limit_hook_z50_drive:
    mov     x14, x8
    mov     x15, x30
    bl      af_z50mc_get_bounds
    mov     w9, w8
    mov     x8, x14
    mov     x30, x15
    ldr     w2, [x20, #36]
    cbz     w9, .Lz50_drv_done
    cmp     w2, w12
    csel    w2, w12, w2, lt
    cmp     w2, w13
    csel    w2, w13, w2, gt
.Lz50_drv_done:
    b       stock_z50_drive_next
    .size af_limit_hook_z50_drive, . - af_limit_hook_z50_drive
