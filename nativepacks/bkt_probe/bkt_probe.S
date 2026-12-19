/* SPDX-License-Identifier: GPL-3.0-only */
/* Stage 1.5 Focus Bracket Probe native component for Nikon Z8 C3.11 (slot 0x409D0000).
 *
 * Strictly passive telemetry by default (vd_delay_cfg = 0).
 * When vd_delay_cfg (1..3) is selected in menu, defers 1..3 ready Vd ticks at
 * 0x40F7A244 after each State 0x0e transition (with 1.5s CNTPCT_EL0 watchdog).
 *
 * Data page at 0x409D1000:
 *   +0x00: u32 marker (0x50524231 = "PRB1")
 *   +0x04: u32 vd_delay_cfg (0..3)
 *   +0x08: u32 ring_head (monotonic event counter, idx = head & 63)
 *   +0x0C: u32 vd_armed (remaining Vd defer ticks)
 *   +0x10: u64 cntfrq
 *   +0x18: u64 last_s9_t
 *   +0x20: u64 last_s0e_t
 *   +0x28: u64 last_s0f_t
 *   +0x30: u64 last_dt_9_0e
 *   +0x38: u64 last_dt_0e_0f
 *   +0x40: u64 last_dt_9_0f
 *   +0x48: u64 last_494_t
 *   +0x50: u64 last_cmd_t
 *   +0x58: u64 last_cb_t
 *   +0x60: u64 last_dt_cmd_cb
 *   +0x68: u32 s9_cnt
 *   +0x6C: u32 s0e_cnt
 *   +0x70: u32 s0f_cnt
 *   +0x74: u32 hook494_cnt
 *   +0x78: u32 onvd_ready_cnt
 *   +0x7C: u32 onvd_defer_cnt
 *   +0x80: u32 cmd_cnt
 *   +0x84: u32 cmd_fail_cnt
 *   +0x88: u32 cb_cnt
 *   +0x8C: u32 rel_ctrl_cnt
 *   +0x90: u32 last_rel_mode
 *   +0x94: u32 last_hsfc
 *   +0x98: u32 last_state61c
 *   +0x9C: u32 last_cb_state
 *   +0xA0: u32 last_cmd_ret
 *   +0xA4: u32 last_cmd_state
 *   +0xA8: i32 last_cb_pos
 *   +0xAC: u32 state_seen_mask (bitmask of CaptureService new_state values)
 *   +0xB0: u32 probe_ver (4 = Stage 1.5d fsm2 6->0 arms onvd_gate)
 *   +0xB4: u32 unlock_cnt (0x41068A3C entry count)
 *   +0xB8: u32 onvd_state_mask (bitmask of cap_state when OnVd ready fires)
 *   +0xBC: i32 last_cmd_pos
 *   +0xC0: u32 fsm2_cnt (0x40F8A39C state write count)
 *   +0xC4: u32 fsm2_state_mask (bitmask of FSM2 new_state values)
 *   +0xC8: u32 last_unlock_lr (caller LR of 0x41068A3C)
 *   +0xCC: u32 last_fsm2_state
 *   +0xD0: u64 last_unlock_t
 *   +0xD8: u64 last_fsm2_t
 *   +0xE0: u32 last_unlock_arg0
 *   +0xE4: u32 fsm2_s4_cnt
 *   +0xE8: u32 fsm2_s5_cnt
 *   +0xEC: u32 fsm2_s6_cnt
 *   +0xF0: u64 last_arm_t (cntpct when fsm2 6->0 armed vd_armed)
 *   +0xF8: u32 arm_cnt (fsm2 6->0 arm count)
 *   +0xFC: u32 onvd_log_next_pass (1 = log next PASS after arming)
 *   +0x100..+0x8FF: 64 x 32-byte ring entries:
 *     +0x00: u64 cntpct
 *     +0x08: u32 tag (1=cap_state, 2=lens_cmd_ret, 3=lens_cb, 4=onvd_gate, 5=rel_ctrl, 6=hook494, 7=lens_unlock, 8=fsm2_state)
 *     +0x0C: u32 a0
 *     +0x10: u32 a1
 *     +0x14: u32 a2
 *     +0x18: u32 a3
 *     +0x1C: u32 a4
 */

.macro LOAD_DATA reg
    movz    \reg, #0x1000
    movk    \reg, #0x409d, lsl #16
.endm

.macro LOAD_ADDR64 reg, hi32, hi16, lo16
    movz    \reg, #\lo16
    movk    \reg, #\hi16, lsl #16
    movk    \reg, #\hi32, lsl #32
.endm

    .section .text.bkt_probe_init, "ax", %progbits
    .balign 4
    .global bkt_probe_init
    .type bkt_probe_init, %function
bkt_probe_init:
    cbz     x0, .Larg_err
    cbz     x1, .Larg_err
    ldr     w9, [x0]                     /* host->abi */
    ldr     w11, [x0, #4]                /* host->bytes */
    mov     w10, #40                     /* sizeof(FxNativePackHost) */
    cmp     w9, #1                       /* FX_NATIVE_PACK_ABI */
    ccmp    w11, w10, #0, eq
    b.lo    .Larg_err

    LOAD_DATA x9
    ldr     w10, [x9]
    movz    w11, #0x4231
    movk    w11, #0x5052, lsl #16        /* "PRB1" */
    cmp     w10, w11
    b.eq    .Lseeded

    /* Zero header + ring + timer state (+0xD00..+0xDFF) on first init */
    mov     x12, x9
    add     x13, x9, #0xE00
.Lzero_loop:
    stp     xzr, xzr, [x12], #16
    cmp     x12, x13
    b.lo    .Lzero_loop

    mrs     x12, cntfrq_el0
    str     x12, [x9, #0x10]
    mov     w12, #6
    str     w12, [x9, #0xB0]             /* probe_ver = 6 (Stage 1.5f non-blocking alarm) */
    dmb     ishst
    str     w11, [x9]                    /* marker last */
.Lseeded:
    mov     w9, #56                      /* sizeof(FxNativePackExports) */
    mov     w10, #1                      /* FX_NATIVE_PACK_ABI */
    stp     w10, w9, [x1]
    stp     xzr, xzr, [x1, #8]
    stp     xzr, xzr, [x1, #16]
    adr     x10, .Lpending
    adr     x11, .Levent
    adr     x12, .Lcontext
    stp     x11, x10, [x1, #40]
    str     x12, [x1, #32]
    mov     w0, #0
    ret
.Larg_err:
    mov     w0, #1
    ret
    .size bkt_probe_init, . - bkt_probe_init

    .balign 4
    .type .Levent, %function
.Levent:
    sub     w9, w1, #1
    cmp     w9, #5
    mov     w0, #1
    mov     w9, #0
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


/* uint64_t bkt_probe_set_cfg(uint32_t vd_delay_cfg, uint32_t reset_counters)
 * Bound at 0x409D0100 as FX_BIND_FUNCTION. */
    .section .text.bkt_probe_set_cfg, "ax", %progbits
    .balign 4
    .global bkt_probe_set_cfg
    .type bkt_probe_set_cfg, %function
bkt_probe_set_cfg:
    LOAD_DATA x9
    cmp     w0, #3
    mov     w10, #3
    csel    w0, w0, w10, ls
    str     w0, [x9, #0x04]              /* vd_delay_cfg */
    cbnz    w0, .Lcfg_keep_armed
    str     wzr, [x9, #0x0C]             /* clear gate_state when OFF */
    str     wzr, [x9, #0xFC]             /* clear onvd_log_next_pass when OFF */
    str     wzr, [x9, #0xD24]            /* clear bkt_wake_pending when OFF */
.Lcfg_keep_armed:
    cbz     w1, .Lcfg_done
    /* Reset ring_head and summary counters (preserve bkt_timer/timer_inited) */
    str     wzr, [x9, #0x08]
    str     wzr, [x9, #0x0C]
    str     wzr, [x9, #0xD24]
    str     wzr, [x9, #0xD28]
    str     wzr, [x9, #0xD2C]
    add     x10, x9, #0x18
    add     x11, x9, #0xB0
.Lcfg_zero:
    str     xzr, [x10], #8
    cmp     x10, x11
    b.lo    .Lcfg_zero
    str     wzr, [x9, #0xB4]             /* clear unlock_cnt */
    str     wzr, [x9, #0xB8]             /* clear onvd_state_mask */
    str     wzr, [x9, #0xBC]             /* clear last_cmd_pos */
    add     x10, x9, #0xC0
    add     x11, x9, #0x100
.Lcfg_zero2:
    str     xzr, [x10], #8
    cmp     x10, x11
    b.lo    .Lcfg_zero2
.Lcfg_done:
    dmb     ishst
    mov     w0, #0
    ret
    .size bkt_probe_set_cfg, . - bkt_probe_set_cfg


/* Internal helper: bkt_probe_log
 * Inputs:
 *   x9  = DATA_PAGE (0x409D1000)
 *   x10 = cntpct
 *   w11 = tag
 *   w12 = a0
 *   w13 = a1
 *   w14 = a2
 *   w15 = a3
 *   w8  = a4
 * Clobbers: x16, x17 only! Preserves x0..x7, x8..x15. */
    .section .text.bkt_probe_log, "ax", %progbits
    .balign 4
    .global bkt_probe_log
    .type bkt_probe_log, %function
bkt_probe_log:
    add     x9, x9, #0x08                /* x9 = &ring_head */
.Llog_retry:
    ldxr    w17, [x9]
    add     w17, w17, #1
    stlxr   w16, w17, [x9]
    cbnz    w16, .Llog_retry
    sub     x9, x9, #0x08                /* restore x9 = DATA_PAGE */
    sub     w17, w17, #1
    and     w17, w17, #63                /* slot = old_head & 63 */
    add     x16, x9, #0x100
    add     x16, x16, x17, lsl #5        /* entry = base + 0x100 + slot*32 */
    str     x10, [x16, #0x00]
    stp     w11, w12, [x16, #0x08]
    stp     w13, w14, [x16, #0x10]
    stp     w15, w8,  [x16, #0x18]
    ret
    .size bkt_probe_log, . - bkt_probe_log


/* Hook 1: CaptureService SetState at 0x40F77004 (preimage: cmp w2, #17)
 * Live: w2 = new_state, w19 = old_state, w20 = event. */
    .section .text.bkt_probe_hook_cap_state, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_cap_state
    .type bkt_probe_hook_cap_state, %function
bkt_probe_hook_cap_state:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0

    /* Read rel_mode [0x0A03BC7B08], hsfc [0x0A03BC22D4], pos [0x0A03B984D8] */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x7b08
    ldr     w14, [x16]                   /* a2 = rel_mode */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x22d4
    ldr     w15, [x16]                   /* a3 = hsfc */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = pos */

    str     w14, [x9, #0x90]
    str     w15, [x9, #0x94]

    /* Record new_state in state_seen_mask (+0xAC) */
    cmp     w2, #31
    b.hi    .Lcap_mask_hi
    mov     w16, #1
    lsl     w16, w16, w2
    b       .Lcap_mask_or
.Lcap_mask_hi:
    mov     w16, #0x80000000
.Lcap_mask_or:
    ldr     w17, [x9, #0xAC]
    orr     w17, w17, w16
    str     w17, [x9, #0xAC]

    /* Track State 9, 0x0e, 0x0f timestamps & deltas */
    cmp     w2, #9
    b.ne    .Lcap_chk_0e
    str     x10, [x9, #0x18]             /* last_s9_t */
    ldr     w16, [x9, #0x68]
    add     w16, w16, #1
    str     w16, [x9, #0x68]
    b       .Lcap_log

.Lcap_chk_0e:
    cmp     w2, #14
    b.ne    .Lcap_chk_0f
    str     x10, [x9, #0x20]             /* last_s0e_t */
    ldr     x16, [x9, #0x18]
    sub     x16, x10, x16
    str     x16, [x9, #0x30]             /* last_dt_9_0e */
    ldr     w16, [x9, #0x6C]
    add     w16, w16, #1
    str     w16, [x9, #0x6C]
    b       .Lcap_log

.Lcap_chk_0f:
    cmp     w2, #15
    b.ne    .Lcap_log
    str     x10, [x9, #0x28]             /* last_s0f_t */
    ldr     x16, [x9, #0x20]
    sub     x16, x10, x16
    str     x16, [x9, #0x38]             /* last_dt_0e_0f */
    ldr     x16, [x9, #0x18]
    sub     x16, x10, x16
    str     x16, [x9, #0x40]             /* last_dt_9_0f */
    ldr     w16, [x9, #0x70]
    add     w16, w16, #1
    str     w16, [x9, #0x70]

.Lcap_log:
    /* Stage 1.5b: filter 30Hz Live View idle 9->9 spam from ring buffer */
    cmp     w2, #9
    ccmp    w19, #9, #0, eq
    b.eq    .Lcap_done
    mov     w11, #1                      /* tag = 1 (cap_state) */
    and     w12, w2, #0xffff
    orr     w12, w12, w19, lsl #16       /* a0 = (old << 16) | new */
    mov     w13, w20                     /* a1 = event */
    bl      bkt_probe_log
.Lcap_done:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    cmp     w2, #17                      /* original instruction at 0x40F77004 */
    b       stock_cap_state_next
    .size bkt_probe_hook_cap_state, . - bkt_probe_hook_cap_state


/* Hook 2: State 0x0e post-0x41068a3c at 0x40F77494 (preimage: mov x8, #0x22d4) */
    .section .text.bkt_probe_hook_494, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_494
    .type bkt_probe_hook_494, %function
bkt_probe_hook_494:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    str     x10, [x9, #0x48]             /* last_494_t */
    ldr     w16, [x9, #0x74]
    add     w16, w16, #1
    str     w16, [x9, #0x74]

    ldr     x16, [x9, #0x20]
    sub     x12, x10, x16                /* a0 = dt from s0e (ticks) */
    LOAD_ADDR64 x16, 0x0a, 0x045b, 0x6fa4
    ldr     w13, [x16]                   /* a1 = [0x0a045b6fa4] */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x22d4
    ldr     w14, [x16]                   /* a2 = hsfc */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x7b08
    ldr     w15, [x16]                   /* a3 = rel_mode */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = pos */
    mov     w11, #6                      /* tag = 6 (hook494) */
    bl      bkt_probe_log

    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    mov     x8, #0x22d4                  /* original instruction at 0x40F77494 */
    b       stock_hook494_next
    .size bkt_probe_hook_494, . - bkt_probe_hook_494


/* Hook 3: Non-blocking Barrier Gate at 0x40F86B34 (Stage 1.5f)
 * Data page timer state (+0xD00..+0xD2F):
 *   +0xD00..+0xD1F: 32-byte RTOS alarm timer struct
 *   +0xD20: u32 timer_inited (0/1)
 *   +0xD24: u32 bkt_wake_pending (0/1, set by ISR callback)
 *   +0xD28: u32 timer_fire_cnt
 *   +0xD2C: u32 timer_cancel_cnt
 * gate_state (+0x0C): 0=IDLE, 1=WAITING, 2=WOKEN
 */
    .section .text.bkt_probe_hook_onvd, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_onvd
    .type bkt_probe_hook_onvd, %function
bkt_probe_hook_onvd:
    bics    wzr, w8, w28
    b.ne    .Lbar_orig_defer

    stp     x0,  x1,  [sp, #-160]!
    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x30, [sp, #144]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    ldr     w16, [x9, #0x78]
    add     w16, w16, #1
    str     w16, [x9, #0x78]             /* barrier_ready_cnt++ */

    ldr     w13, [x9, #0x04]             /* delay_cfg (0..3) */
    cbz     w13, .Lbar_log_pass_off

    /* Check CaptureService cancel/stop flag at 0x0A03BC2AC1 */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x2ac1
    ldrb    w16, [x16]
    cmp     w16, #1
    b.eq    .Lbar_cancel_pass

    ldr     w16, [x9, #0x0C]             /* gate_state: 0=IDLE, 1=WAITING, 2=WOKEN */
    cmp     w16, #2
    b.eq    .Lbar_woken_pass
    cmp     w16, #1
    b.eq    .Lbar_waiting

    /* State 0 (IDLE): lazy-init RTOS alarm timer once */
    ldr     w16, [x9, #0xD20]
    cbnz    w16, .Lbar_arm_timer
    add     x0,  x9, #0xD00
    adr     x1,  bkt_probe_timer_cb
    mov     x2,  xzr
    bl      stock_timer_init
    LOAD_DATA x9
    ldr     w14, [x9, #0xD00]            /* almid */
    cmp     w14, #0
    b.le    .Lbar_timer_err
    mov     w16, #1
    str     w16, [x9, #0xD20]            /* timer_inited = 1 */
    mrs     x10, cntpct_el0
    ldr     w13, [x9, #0x04]

.Lbar_arm_timer:
    str     x10, [x9, #0xF0]             /* last_arm_t */
    ldr     w16, [x9, #0x7C]
    add     w16, w16, #1
    str     w16, [x9, #0x7C]             /* barrier_defer_cnt++ */
    mov     w16, #1
    str     w16, [x9, #0x0C]             /* gate_state = 1 (WAITING) */
    str     wzr, [x9, #0xD24]            /* bkt_wake_pending = 0 */
    dmb     ishst

    mov     w14, #50
    mul     w14, w13, w14                /* a2 = delay_ticks (50 / 100 / 150) */
    mov     w11, #4                      /* tag = 4 (barrier_gate) */
    mov     w12, #1                      /* a0 = 1 (DEFER) */
    mov     w13, w28                     /* a1 = w28 (barrier mask) */
    mov     w15, w29                     /* a3 = w29 (incoming mask) */
    mov     w8,  w26                     /* a4 = w26 */
    bl      bkt_probe_log

    LOAD_DATA x9
    add     x0,  x9, #0xD00
    ldr     w1,  [x9, #0x04]
    mov     w2,  #50
    mul     w1,  w1, w2
    bl      stock_timer_start
    b       .Lbar_restore_defer

.Lbar_waiting:
    /* Another event arrived while timer is armed: check 1.5s watchdog */
    ldr     x16, [x9, #0xF0]
    sub     x14, x10, x16                /* elapsed */
    ldr     x16, [x9, #0x10]             /* cntfrq */
    add     x16, x16, x16, lsr #1        /* 1.5 * cntfrq */
    cmp     x14, x16
    b.lo    .Lbar_restore_defer

    /* Watchdog expired: stop timer and pass */
    ldr     w16, [x9, #0xD2C]
    add     w16, w16, #1
    str     w16, [x9, #0xD2C]            /* timer_cancel_cnt++ */
    str     wzr, [x9, #0x0C]
    str     wzr, [x9, #0xD24]
    dmb     ishst
    add     x0,  x9, #0xD00
    bl      stock_timer_stop
    LOAD_DATA x9
    mrs     x10, cntpct_el0
    ldr     x16, [x9, #0xF0]
    sub     x14, x10, x16
    mov     w12, #4                      /* a0 = 4 (PASS_WATCHDOG) */
    b       .Lbar_do_log_pass

.Lbar_cancel_pass:
    ldr     w16, [x9, #0xD2C]
    add     w16, w16, #1
    str     w16, [x9, #0xD2C]            /* timer_cancel_cnt++ */
    ldr     w16, [x9, #0x0C]
    ldr     w17, [x9, #0xD20]
    str     wzr, [x9, #0x0C]
    str     wzr, [x9, #0xD24]
    dmb     ishst
    cmp     w16, #1
    b.ne    .Lbar_cancel_log
    cbz     w17, .Lbar_cancel_log
    add     x0,  x9, #0xD00
    bl      stock_timer_stop
    LOAD_DATA x9
    mrs     x10, cntpct_el0
.Lbar_cancel_log:
    mov     w12, #3                      /* a0 = 3 (PASS_CANCEL) */
    mov     w14, #0
    b       .Lbar_do_log_pass

.Lbar_timer_err:
    mov     w12, #5                      /* a0 = 5 (PASS_TIMER_ERR), w14 = almid err */
    b       .Lbar_do_log_pass

.Lbar_woken_pass:
    str     wzr, [x9, #0x0C]             /* gate_state = 0 */
    dmb     ishst
    ldr     x16, [x9, #0xF0]
    sub     x14, x10, x16                /* a2 = dt_ticks */
    mov     w12, #2                      /* a0 = 2 (PASS_WOKEN) */
    b       .Lbar_do_log_pass

.Lbar_log_pass_off:
    mov     w12, #0                      /* a0 = 0 (PASS_OFF) */
    mov     w14, #0
.Lbar_do_log_pass:
    mov     w11, #4                      /* tag = 4 (barrier_gate) */
    mov     w13, w28                     /* a1 = w28 */
    mov     w15, w29                     /* a3 = w29 */
    mov     w8,  w26                     /* a4 = w26 */
    bl      bkt_probe_log

    ldp     x18, x30, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldp     x0,  x1,  [sp], #160
    b       stock_barrier_pass

.Lbar_restore_defer:
    ldp     x18, x30, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldp     x0,  x1,  [sp], #160
.Lbar_orig_defer:
    b       stock_barrier_defer
    .size bkt_probe_hook_onvd, . - bkt_probe_hook_onvd


/* RTOS Alarm callback (ISR context): set bkt_wake_pending and wake CaptureService event flag */
    .section .text.bkt_probe_timer_cb, "ax", %progbits
    .balign 4
    .global bkt_probe_timer_cb
    .type bkt_probe_timer_cb, %function
bkt_probe_timer_cb:
    LOAD_DATA x9
    ldr     w10, [x9, #0xD28]
    add     w10, w10, #1
    str     w10, [x9, #0xD28]            /* timer_fire_cnt++ */
    mov     w10, #1
    str     w10, [x9, #0xD24]            /* bkt_wake_pending = 1 */
    dmb     ishst
    LOAD_ADDR64 x0, 0x0a, 0x03bb, 0xfd30
    mov     w1,  #1
    b       stock_evt_flg_set
    .size bkt_probe_timer_cb, . - bkt_probe_timer_cb


/* Hook 9: CaptureService event loop at 0x40F6B470 (preimage: tbz w19, #1, #40)
 * Runs in CaptureService task context; safely posts 0x40F85C30(&zero) when alarm fired. */
    .section .text.bkt_probe_hook_evt_loop, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_evt_loop
    .type bkt_probe_hook_evt_loop, %function
bkt_probe_hook_evt_loop:
    LOAD_DATA x9
    ldr     w10, [x9, #0xD24]
    cbz     w10, .Levt_orig

    stp     x0,  x1,  [sp, #-176]!
    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x30, [sp, #144]
    str     xzr, [sp, #160]              /* 4-byte zero payload */

    LOAD_DATA x9
    str     wzr, [x9, #0xD24]            /* bkt_wake_pending = 0 */
    dmb     ishst
    ldr     w10, [x9, #0x0C]
    cmp     w10, #1
    b.ne    .Levt_restore
    mov     w10, #2
    str     w10, [x9, #0x0C]             /* gate_state = 2 (WOKEN) */
    dmb     ishst

    movz    x0,  #0x5c30
    movk    x0,  #0x40f8, lsl #16        /* 0x40F85C30 */
    add     x1,  sp, #160                /* &zero */
    mov     w2,  #4
    mov     x3,  xzr
    bl      stock_post_async_msg

.Levt_restore:
    ldp     x18, x30, [sp, #144]
    ldp     x16, x17, [sp, #128]
    ldp     x14, x15, [sp, #112]
    ldp     x12, x13, [sp, #96]
    ldp     x10, x11, [sp, #80]
    ldp     x8,  x9,  [sp, #64]
    ldp     x6,  x7,  [sp, #48]
    ldp     x4,  x5,  [sp, #32]
    ldp     x2,  x3,  [sp, #16]
    ldp     x0,  x1,  [sp], #176
.Levt_orig:
    tbz     w19, #1, .Levt_skip_bit1
    b       stock_evt_loop_next
.Levt_skip_bit1:
    b       stock_evt_loop_skip1
    .size bkt_probe_hook_evt_loop, . - bkt_probe_hook_evt_loop


/* Hook 4: ReleaseStateControl at 0x40FDB664 (preimage: mov x23, #0x674) */
    .section .text.bkt_probe_hook_rel_ctrl, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_rel_ctrl
    .type bkt_probe_hook_rel_ctrl, %function
bkt_probe_hook_rel_ctrl:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    ldr     w16, [x9, #0x8C]
    add     w16, w16, #1
    str     w16, [x9, #0x8C]             /* rel_ctrl_cnt++ */

    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x7b08
    ldr     w12, [x16]                   /* a0 = rel_mode */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x22d4
    ldr     w13, [x16]                   /* a1 = hsfc */
    LOAD_ADDR64 x16, 0x0a, 0x03bd, 0x061c
    ldr     w14, [x16]                   /* a2 = state61c */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x1ea4
    ldr     w15, [x16]                   /* a3 = cap_state */
    mov     w8,  w0                      /* a4 = w0 (ret of 0x41012c84) */

    str     w12, [x9, #0x90]
    str     w13, [x9, #0x94]
    str     w14, [x9, #0x98]

    mov     w11, #5                      /* tag = 5 (rel_ctrl) */
    bl      bkt_probe_log

    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    mov     x23, #0x674                  /* original instruction at 0x40FDB664 */
    b       stock_rel_ctrl_next
    .size bkt_probe_hook_rel_ctrl, . - bkt_probe_hook_rel_ctrl


/* Hook 5: 0x4106B22C true return at 0x4106B254 (preimage: and w0, w19, #0x1) */
    .section .text.bkt_probe_hook_lens_cmd, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_lens_cmd
    .type bkt_probe_hook_lens_cmd, %function
bkt_probe_hook_lens_cmd:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    str     x10, [x9, #0x50]             /* last_cmd_t */
    ldr     w16, [x9, #0x80]
    add     w16, w16, #1
    str     w16, [x9, #0x80]             /* cmd_cnt++ */

    and     w12, w19, #1                 /* a0 = true ret (0/1) */
    str     w12, [x9, #0xA0]
    cbnz    w12, .Lcmd_ok
    ldr     w16, [x9, #0x84]
    add     w16, w16, #1
    str     w16, [x9, #0x84]             /* cmd_fail_cnt++ */
.Lcmd_ok:
    LOAD_ADDR64 x16, 0x0a, 0x045a, 0x58c4
    ldr     w13, [x16]                   /* a1 = [0x0a045a58c4] */
    str     w13, [x9, #0xA4]
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w14, [x16]                   /* a2 = pos */
    LOAD_ADDR64 x16, 0x0a, 0x045b, 0x6fa4
    ldr     w15, [x16]                   /* a3 = [0x0a045b6fa4] */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x1ea4
    ldr     w8,  [x16]                   /* a4 = cap_state */
    /* Stage 1.5b: skip ring log if cap_state == 9 && pos unchanged && ret != 0 */
    ldr     w17, [x9, #0xBC]             /* prev_cmd_pos */
    str     w14, [x9, #0xBC]             /* update last_cmd_pos */
    cbz     w12, .Lcmd_do_log
    cmp     w8, #9
    ccmp    w14, w17, #0, eq
    b.eq    .Lcmd_done
.Lcmd_do_log:
    mov     w11, #2                      /* tag = 2 (lens_cmd_ret) */
    bl      bkt_probe_log
.Lcmd_done:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    and     w0, w19, #1                  /* original instruction at 0x4106B254 */
    b       stock_lens_cmd_next
    .size bkt_probe_hook_lens_cmd, . - bkt_probe_hook_lens_cmd


/* Hook 6: 0x4106B260 callback entry at 0x4106B260 (preimage: sub sp, sp, #48) */
    .section .text.bkt_probe_hook_lens_cb, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_lens_cb
    .type bkt_probe_hook_lens_cb, %function
bkt_probe_hook_lens_cb:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    str     x10, [x9, #0x58]             /* last_cb_t */
    ldr     x16, [x9, #0x50]             /* last_cmd_t */
    sub     x14, x10, x16                /* a2 = dt_cmd_cb */
    str     x14, [x9, #0x60]             /* last_dt_cmd_cb */
    ldr     w16, [x9, #0x88]
    add     w16, w16, #1
    str     w16, [x9, #0x88]             /* cb_cnt++ */

    LOAD_ADDR64 x16, 0x0a, 0x045a, 0x58c4
    ldr     w12, [x16]                   /* a0 = [0x0a045a58c4] */
    str     w12, [x9, #0x9C]
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w13, [x16]                   /* a1 = pos */
    ldr     w17, [x9, #0xA8]             /* prev_cb_pos */
    str     w13, [x9, #0xA8]
    LOAD_ADDR64 x16, 0x0a, 0x045b, 0x6fa4
    ldr     w15, [x16]                   /* a3 = [0x0a045b6fa4] */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x1ea4
    ldr     w8,  [x16]                   /* a4 = cap_state */
    /* Stage 1.5b: skip ring log if cap_state == 9 && pos unchanged */
    cmp     w8, #9
    ccmp    w13, w17, #0, eq
    b.eq    .Lcb_done
    mov     w11, #3                      /* tag = 3 (lens_cb) */
    bl      bkt_probe_log
.Lcb_done:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    sub     sp, sp, #48                  /* original instruction at 0x4106B260 */
    b       stock_lens_cb_next
    .size bkt_probe_hook_lens_cb, . - bkt_probe_hook_lens_cb


/* Hook 7: LensSeqSelector unlock wrapper 0x41068A3C entry (preimage: stp x19, x30, [sp, #-16]!)
 * Live: x0 = arg0, x30 = caller LR. */
    .section .text.bkt_probe_hook_unlock, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_unlock
    .type bkt_probe_hook_unlock, %function
bkt_probe_hook_unlock:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    str     x10, [x9, #0xD0]             /* last_unlock_t */
    ldr     w16, [x9, #0xB4]
    add     w16, w16, #1
    str     w16, [x9, #0xB4]             /* unlock_cnt++ */

    mov     w12, w30                     /* a0 = caller LR (low 32 bits) */
    mov     w13, w0                      /* a1 = arg0 */
    str     w12, [x9, #0xC8]             /* last_unlock_lr */
    str     w13, [x9, #0xE0]             /* last_unlock_arg0 */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x2abc
    ldr     w14, [x16]                   /* a2 = fsm2_state */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x1ea4
    ldr     w15, [x16]                   /* a3 = cap_state */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = pos */
    mov     w11, #7                      /* tag = 7 (lens_unlock) */
    bl      bkt_probe_log

    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    stp     x19, x30, [sp, #-16]!        /* original instruction at 0x41068A3C */
    b       stock_unlock_next
    .size bkt_probe_hook_unlock, . - bkt_probe_hook_unlock


/* Hook 8: FSM2 state write at 0x40F8A39C (preimage: str w22, [x24])
 * Live: x24 = &fsm2_state (0x0A03BC2ABC, holds old_state), w22 = new_state, w19 = event. */
    .section .text.bkt_probe_hook_fsm2, "ax", %progbits
    .balign 4
    .global bkt_probe_hook_fsm2
    .type bkt_probe_hook_fsm2, %function
bkt_probe_hook_fsm2:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    str     x10, [x9, #0xD8]             /* last_fsm2_t */
    ldr     w16, [x9, #0xC0]
    add     w16, w16, #1
    str     w16, [x9, #0xC0]             /* fsm2_cnt++ */
    str     w22, [x9, #0xCC]             /* last_fsm2_state */

    /* Record new_state in fsm2_state_mask (+0xC4) */
    cmp     w22, #31
    b.hi    .Lfsm2_mask_hi
    mov     w16, #1
    lsl     w16, w16, w22
    b       .Lfsm2_mask_or
.Lfsm2_mask_hi:
    mov     w16, #0x80000000
.Lfsm2_mask_or:
    ldr     w17, [x9, #0xC4]
    orr     w17, w17, w16
    str     w17, [x9, #0xC4]

    /* Track s4/s5/s6 counts */
    cmp     w22, #4
    b.ne    .Lfsm2_chk5
    ldr     w16, [x9, #0xE4]
    add     w16, w16, #1
    str     w16, [x9, #0xE4]
    b       .Lfsm2_log
.Lfsm2_chk5:
    cmp     w22, #5
    b.ne    .Lfsm2_chk6
    ldr     w16, [x9, #0xE8]
    add     w16, w16, #1
    str     w16, [x9, #0xE8]
    b       .Lfsm2_log
.Lfsm2_chk6:
    cmp     w22, #6
    b.ne    .Lfsm2_log
    ldr     w16, [x9, #0xEC]
    add     w16, w16, #1
    str     w16, [x9, #0xEC]

.Lfsm2_log:
    ldr     w17, [x24]                   /* old_state */
    /* Stage 1.5e: passive telemetry only (barrier gate at 0x40F86B34 owns [x9, #0x0C]) */
.Lfsm2_chk_idle:
    /* Skip 0->0 idle spam if any */
    cbnz    w17, .Lfsm2_do_log
    cbz     w22, .Lfsm2_done
.Lfsm2_do_log:
    and     w12, w22, #0xffff
    orr     w12, w12, w17, lsl #16       /* a0 = (old << 16) | new */
    mov     w13, w19                     /* a1 = event */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x7b08
    ldr     w14, [x16]                   /* a2 = rel_mode */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x1ea4
    ldr     w15, [x16]                   /* a3 = cap_state */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = pos */
    mov     w11, #8                      /* tag = 8 (fsm2_state) */
    bl      bkt_probe_log
.Lfsm2_done:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    str     w22, [x24]                   /* original instruction at 0x40F8A39C */
    b       stock_fsm2_next
    .size bkt_probe_hook_fsm2, . - bkt_probe_hook_fsm2