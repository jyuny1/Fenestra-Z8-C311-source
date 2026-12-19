/* SPDX-License-Identifier: GPL-3.0-only */
/* focus_bkt v1 (Blackwater 3-Shot Focus Bracket MVP) for Nikon Z8 C3.11 (slot 0x409E0000).
 *
 * Non-blocking event-driven 3-shot focus bracket over native CH burst:
 *   Frame 1: P0           (zero delay passthrough at barrier_gate)
 *   Frame 2: P0 + step    (move issued after Frame 1 fsm2 6->0; waits for lens_done && flash_done)
 *   Frame 3: P0 - step    (move issued after Frame 2 fsm2 6->0; waits for lens_done && flash_done)
 *   Frame 4+: braked until shutter release ([0x0A03BC2AC1] == 1) or 1.5s watchdog.
 *
 * Active lens focus drive uses stock LensSequencer cmd 0x10 (0x41067BB0), which supports
 * both Z-mount and FTZ/F-mount lenses in lens_seq_state 0xA/0xB and invokes our completion
 * callback focus_bkt_lens_cb(0x4270012, &status) via 0x4106F454 -> 0x41070760.
 *
 * Data page at 0x409E1000:
 *   +0x00: u32 marker          (0x46424B31 = "FBK1")
 *   +0x04: u32 cfg_mode        (0 = OFF, 1 = 3-Shot 0/+/-)
 *   +0x08: u32 cfg_step_idx    (0=15, 1=30, 2=60, 3=120 encoder steps)
 *   +0x0C: u32 cfg_delay_idx   (0=0ms, 1=50ms, 2=100ms, 3=150ms flash interval)
 *   +0x10: u64 cntfrq          (CNTFREQ_EL0, 24 MHz)
 *   +0x18: u32 version         (1)
 *   +0x1C: u32 ring_head       (monotonic event counter, slot = head & 63)
 *
 *   Runtime burst state (+0x20..+0x5F):
 *   +0x20: u32 bkt_active      (0/1)
 *   +0x24: u32 shot_idx        (0=F1, 1=F2, 2=F3, 3=done)
 *   +0x28: u32 burst_done      (0/1, brake active after F3)
 *   +0x2C: u32 gate_state      (0=IDLE, 1=WAITING, 2=WOKEN)
 *   +0x30: u32 lens_done       (0/1)
 *   +0x34: u32 flash_done      (0/1)
 *   +0x38: u32 move_pending    (0/1, set in fsm2 6->0, consumed in evt_loop/barrier)
 *   +0x3C: u32 wake_pending    (0/1, set by timer_cb/lens_cb, consumed in evt_loop)
 *   +0x40: i32 target_0        (P0)
 *   +0x44: i32 target_1        (P0 + step)
 *   +0x48: i32 target_2        (P0 - step)
 *   +0x4C: i32 cur_target      (current move target)
 *   +0x50: u64 last_arm_t      (cntpct when barrier deferred or brake armed)
 *   +0x58: u64 move_arm_t      (cntpct when move was scheduled)
 *
 *   Telemetry counters (+0x60..+0x9F):
 *   +0x60: u32 burst_cnt       (total 3-shot bursts started)
 *   +0x64: u32 move_cnt        (total 0x41067BB0 calls issued)
 *   +0x68: u32 cb_cnt          (total focus_bkt_lens_cb invocations)
 *   +0x6C: u32 cmd_fail_cnt    (0x41067BB0 returned 0 or cb_status != 0)
 *   +0x70: u32 wdg_trip_cnt    (1.5s barrier or 250ms move watchdog trips)
 *   +0x74: u32 defer_cnt       (barrier defer count)
 *   +0x78: u32 timer_fire_cnt  (RTOS alarm fire count)
 *   +0x7C: u32 cancel_cnt      (shutter release cancel count)
 *   +0x80: i32 last_p0         (P0 of latest burst)
 *   +0x84: i32 last_cb_pos     (encoder pos at latest lens_cb)
 *   +0x88: u32 last_cb_status  (status word from latest lens_cb)
 *   +0x8C: u32 bkt_issuing_cmd (1 while inside 0x41067BB0)
 *   +0x90: u64 last_move_dt    (ticks from move_arm_t to lens_cb)
 *   +0x98: u32 rel_ctrl_cnt    (rel_ctrl invocations)
 *   +0x9C: u32 poll_rearm_cnt  (10ms poll re-arm count when timer beat lens_cb)
 *
 *   Ring buffer (+0x100..+0x8FF): 64 x 32-byte entries:
 *     +0x00: u64 cntpct
 *     +0x08: u32 tag (1=barrier, 2=fsm2_6_0, 3=move_dispatch, 4=lens_cb, 5=rel_ctrl, 6=evt_wake)
 *     +0x0C: u32 a0
 *     +0x10: u32 a1
 *     +0x14: u32 a2
 *     +0x18: u32 a3
 *     +0x1C: u32 a4
 *
 *   RTOS Alarm Timer state (+0xD00..+0xD3F):
 *   +0xD00..+0xD1F: 32-byte RTOS alarm timer struct
 *   +0xD20: u32 timer_inited   (0/1)
 *   +0xD24: u32 timer_running  (0/1)
 */

.macro LOAD_DATA reg
    movz    \reg, #0x1000
    movk    \reg, #0x409e, lsl #16
.endm

.macro LOAD_ADDR64 reg, hi32, hi16, lo16
    movz    \reg, #\lo16
    movk    \reg, #\hi16, lsl #16
    movk    \reg, #\hi32, lsl #32
.endm

    .section .text.focus_bkt_init, "ax", %progbits
    .balign 4
    .global focus_bkt_init
    .type focus_bkt_init, %function
focus_bkt_init:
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
    movz    w11, #0x4B31
    movk    w11, #0x4642, lsl #16        /* "FBK1" */
    cmp     w10, w11
    b.eq    .Lseeded

    /* Zero header + ring + timer state (+0x000..+0xDFF) on first init */
    mov     x12, x9
    add     x13, x9, #0xE00
.Lzero_loop:
    stp     xzr, xzr, [x12], #16
    cmp     x12, x13
    b.lo    .Lzero_loop

    /* Defaults: mode=0 (OFF), step_idx=1 (30 steps), delay_idx=1 (50 ms) */
    mov     w12, #1
    str     w12, [x9, #0x08]             /* cfg_step_idx = 1 (30) */
    str     w12, [x9, #0x0C]             /* cfg_delay_idx = 1 (50 ms) */
    str     w12, [x9, #0x18]             /* version = 1 */
    mrs     x12, cntfrq_el0
    str     x12, [x9, #0x10]             /* cntfrq */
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
    .size focus_bkt_init, . - focus_bkt_init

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


/* uint64_t focus_bkt_set_cfg(uint32_t mode, uint32_t step_idx, uint32_t delay_idx, uint32_t reset)
 * Bound at 0x409E0100 as FX_BIND_FUNCTION. */
    .section .text.focus_bkt_set_cfg, "ax", %progbits
    .balign 4
    .global focus_bkt_set_cfg
    .type focus_bkt_set_cfg, %function
focus_bkt_set_cfg:
    LOAD_DATA x9
    cmp     w0, #1
    mov     w10, #1
    csel    w0, w0, w10, ls
    cmp     w1, #3
    mov     w10, #3
    csel    w1, w1, w10, ls
    cmp     w2, #3
    csel    w2, w2, w10, ls
    str     w0, [x9, #0x04]              /* cfg_mode */
    str     w1, [x9, #0x08]              /* cfg_step_idx */
    str     w2, [x9, #0x0C]              /* cfg_delay_idx */

    cbnz    w0, .Lcfg_chk_reset
    /* When OFF, clear active runtime state */
    stp     xzr, xzr, [x9, #0x20]        /* bkt_active, shot_idx, burst_done, gate_state */
    stp     xzr, xzr, [x9, #0x30]        /* lens_done, flash_done, move_pending, wake_pending */
.Lcfg_chk_reset:
    cbz     w3, .Lcfg_done
    str     wzr, [x9, #0x1C]             /* ring_head */
    stp     xzr, xzr, [x9, #0x60]
    stp     xzr, xzr, [x9, #0x70]
    stp     xzr, xzr, [x9, #0x80]
    stp     xzr, xzr, [x9, #0x90]
.Lcfg_done:
    dmb     ishst
    mov     w0, #0
    ret
    .size focus_bkt_set_cfg, . - focus_bkt_set_cfg


/* Internal helper: focus_bkt_log
 * Inputs: x9=DATA_PAGE, x10=cntpct, w11=tag, w12=a0, w13=a1, w14=a2, w15=a3, w8=a4
 * Clobbers: x16, x17 only. Preserves x0..x15. */
    .section .text.focus_bkt_log, "ax", %progbits
    .balign 4
    .global focus_bkt_log
    .type focus_bkt_log, %function
focus_bkt_log:
    add     x9, x9, #0x1C                /* &ring_head */
.Llog_retry:
    ldxr    w17, [x9]
    add     w17, w17, #1
    stlxr   w16, w17, [x9]
    cbnz    w16, .Llog_retry
    sub     x9, x9, #0x1C                /* restore DATA_PAGE */
    sub     w17, w17, #1
    and     w17, w17, #63
    add     x16, x9, #0x100
    add     x16, x16, x17, lsl #5        /* entry = base + 0x100 + slot*32 */
    str     x10, [x16, #0x00]
    stp     w11, w12, [x16, #0x08]
    stp     w13, w14, [x16, #0x10]
    stp     w15, w8,  [x16, #0x18]
    ret
    .size focus_bkt_log, . - focus_bkt_log


/* Internal helper: focus_bkt_dispatch_move (called in CaptureService task context, no locks held)
 * Issues 0x41067BB0(&params(cur_target), focus_bkt_lens_cb) and starts RTOS alarm timer.
 * Follows AAPCS64 (clobbers x0..x18). */
    .section .text.focus_bkt_dispatch_move, "ax", %progbits
    .balign 4
    .global focus_bkt_dispatch_move
    .type focus_bkt_dispatch_move, %function
focus_bkt_dispatch_move:
    sub     sp, sp, #0x60
    stp     x19, x20, [sp, #0x40]
    stp     x21, x30, [sp, #0x50]

    LOAD_DATA x19
    str     wzr, [x19, #0x38]            /* move_pending = 0 */
    dmb     ishst

    /* Lazy-init RTOS alarm timer once */
    ldr     w8, [x19, #0xD20]
    cbnz    w8, .Ldm_timer_ready
    add     x0, x19, #0xD00
    adr     x1, focus_bkt_timer_cb
    mov     x2, xzr
    bl      stock_timer_init
    ldr     w8, [x19, #0xD00]            /* almid */
    cmp     w8, #0
    b.le    .Ldm_timer_skip
    mov     w8, #1
    str     w8, [x19, #0xD20]            /* timer_inited = 1 */
.Ldm_timer_ready:
    ldr     w1, [x19, #0x0C]             /* cfg_delay_idx (0..3) */
    cbz     w1, .Ldm_no_delay
    mov     w2, #50
    mul     w1, w1, w2                   /* 50 / 100 / 150 ms */
    mov     w8, #1
    str     w8, [x19, #0xD24]            /* timer_running = 1 */
    dmb     ishst
    add     x0, x19, #0xD00
    bl      stock_timer_start
    b       .Ldm_build_params

.Ldm_no_delay:
    /* Even with 0ms flash delay, start a 20ms safety poll timer in case lens_cb is missed */
    mov     w8, #1
    str     w8, [x19, #0x34]             /* flash_done = 1 immediately */
    str     w8, [x19, #0xD24]            /* timer_running = 1 */
    dmb     ishst
    add     x0, x19, #0xD00
    mov     w1, #20
    bl      stock_timer_start
    b       .Ldm_build_params

.Ldm_timer_skip:
    mov     w8, #1
    str     w8, [x19, #0x34]             /* flash_done = 1 fallback */
    dmb     ishst

.Ldm_build_params:
    /* Build 0x30-byte AfPosDriveParams at [sp, #0x00..#0x2F], matching 0x40DEF080 layout.
     * Copy template fields from last stock AF request at 0x0A037D2040. */
    stp     xzr, xzr, [sp, #0x00]
    stp     xzr, xzr, [sp, #0x10]
    stp     xzr, xzr, [sp, #0x20]

    LOAD_ADDR64 x8, 0x0a, 0x037d, 0x2040
    ldrh    w10, [x8, #0x4a]             /* speed/profile */
    ldp     w11, w12, [x8, #0x3c]
    ldp     w13, w14, [x8, #0x34]
    ldr     w9,  [x8, #0x04]
    ldr     w15, [x8, #0x50]

    ldr     w20, [x19, #0x4C]            /* w20 = cur_target */
    str     w20, [sp, #0x00]             /* +0x00: target_pos */
    strh    w10, [sp, #0x04]             /* +0x04: speed/profile */
    stp     w11, w12, [sp, #0x08]        /* +0x08..+0x0F */
    stp     w13, w14, [sp, #0x10]        /* +0x10..+0x17 */
    str     w9,  [sp, #0x18]             /* +0x18 */
    mov     w9,  #1
    stp     w9,  w9,  [sp, #0x1C]        /* +0x1C = 1, +0x20 = 1 */
    str     wzr, [sp, #0x24]             /* +0x24 = 0 */
    mov     w10, #2
    stp     w15, w10, [sp, #0x28]        /* +0x28 = [af+0x50], +0x2C = 2 (required for Z-mount) */

    LOAD_ADDR64 x8, 0x0a, 0x03b9, 0x84d8
    ldr     w21, [x8]                    /* w21 = pos_before */

    mov     w8, #1
    str     w8, [x19, #0x8C]             /* bkt_issuing_cmd = 1 */
    dmb     ishst
    mov     x0, sp
    adr     x1, focus_bkt_lens_cb
    bl      stock_lens_drive_pos
    str     wzr, [x19, #0x8C]            /* bkt_issuing_cmd = 0 */
    and     w14, w0, #1                  /* ret (0/1) */

    ldr     w8, [x19, #0x64]
    add     w8, w8, #1
    str     w8, [x19, #0x64]             /* move_cnt++ */

    cbnz    w14, .Ldm_log
    /* Command rejected: increment fail count and unblock lens_done */
    ldr     w8, [x19, #0x6C]
    add     w8, w8, #1
    str     w8, [x19, #0x6C]             /* cmd_fail_cnt++ */
    mov     w8, #1
    str     w8, [x19, #0x30]             /* lens_done = 1 */
    dmb     ishst

.Ldm_log:
    mov     x9,  x19
    mrs     x10, cntpct_el0
    mov     w11, #3                      /* tag = 3 (move_dispatch) */
    ldr     w12, [x19, #0x24]            /* a0 = shot_idx */
    mov     w13, w21                     /* a1 = pos_before */
    /* w14 = ret */
    mov     w15, w20                     /* a3 = cur_target */
    LOAD_ADDR64 x8, 0x0a, 0x045a, 0x58c4
    ldr     w8, [x8]                     /* a4 = lens_seq_state */
    bl      focus_bkt_log

    ldp     x21, x30, [sp, #0x50]
    ldp     x19, x20, [sp, #0x40]
    add     sp, sp, #0x60
    ret
    .size focus_bkt_dispatch_move, . - focus_bkt_dispatch_move


/* RTOS Alarm callback (ISR context):
 * Marks flash_done = 1 and wakes CaptureService evt_loop to either release barrier
 * or run a 10ms encoder-poll re-arm if lens_cb has not yet arrived. */
    .section .text.focus_bkt_timer_cb, "ax", %progbits
    .balign 4
    .global focus_bkt_timer_cb
    .type focus_bkt_timer_cb, %function
focus_bkt_timer_cb:
    LOAD_DATA x9
    ldr     w10, [x9, #0x78]
    add     w10, w10, #1
    str     w10, [x9, #0x78]             /* timer_fire_cnt++ */
    str     wzr, [x9, #0xD24]            /* timer_running = 0 */
    mov     w10, #1
    str     w10, [x9, #0x34]             /* flash_done = 1 */
    str     w10, [x9, #0x3C]             /* wake_pending = 1 */
    dmb     ish
    LOAD_ADDR64 x0, 0x0a, 0x03bb, 0xfd30
    mov     w1, #1
    b       stock_evt_flg_set
    .size focus_bkt_timer_cb, . - focus_bkt_timer_cb


/* LensSequencer cmd 0x10 completion callback (invoked via 0x4106F454 -> 0x41070760).
 * Inputs: w0 = 0x4270012, x1 = &status (0 = OK). */
    .section .text.focus_bkt_lens_cb, "ax", %progbits
    .balign 4
    .global focus_bkt_lens_cb
    .type focus_bkt_lens_cb, %function
focus_bkt_lens_cb:
    stp     x19, x30, [sp, #-32]!
    stp     x20, x21, [sp, #16]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    ldr     w12, [x9, #0x68]
    add     w12, w12, #1
    str     w12, [x9, #0x68]             /* cb_cnt++ */

    mov     w12, #0
    cbz     x1, .Llcb_no_stat
    ldr     w12, [x1]
.Llcb_no_stat:
    str     w12, [x9, #0x88]             /* last_cb_status */
    cbz     w12, .Llcb_ok
    ldr     w13, [x9, #0x6C]
    add     w13, w13, #1
    str     w13, [x9, #0x6C]             /* cmd_fail_cnt++ */
.Llcb_ok:
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w13, [x16]                   /* pos */
    str     w13, [x9, #0x84]             /* last_cb_pos */
    ldr     x16, [x9, #0x58]             /* move_arm_t */
    sub     x14, x10, x16                /* dt_ticks */
    str     x14, [x9, #0x90]             /* last_move_dt */

    mov     w11, #4                      /* tag = 4 (lens_cb) */
    ldr     w15, [x9, #0x4C]             /* a3 = cur_target */
    ldr     w8,  [x9, #0x24]             /* a4 = shot_idx */
    bl      focus_bkt_log

    LOAD_DATA x9
    cbnz    w12, .Llcb_arrived           /* error status: unblock immediately */
    subs    w16, w13, w15                /* pos - cur_target */
    cneg    w16, w16, mi                 /* |pos - cur_target| */
    cmp     w16, #3
    b.gt    .Llcb_ret                    /* motor still moving; let timer poll encoder */

.Llcb_arrived:
    mov     w10, #1
    str     w10, [x9, #0x30]             /* lens_done = 1 */
    dmb     ish                          /* full barrier before checking flash_done */

    ldr     w11, [x9, #0x34]             /* flash_done */
    cbz     w11, .Llcb_ret
    ldr     w11, [x9, #0x2C]             /* gate_state */
    cmp     w11, #1
    b.ne    .Llcb_ret

    str     w10, [x9, #0x3C]             /* wake_pending = 1 */
    dmb     ishst
    LOAD_ADDR64 x0, 0x0a, 0x03bb, 0xfd30
    mov     w1, #1
    ldp     x20, x21, [sp, #16]
    ldp     x19, x30, [sp], #32
    b       stock_evt_flg_set

.Llcb_ret:
    ldp     x20, x21, [sp, #16]
    ldp     x19, x30, [sp], #32
    ret
    .size focus_bkt_lens_cb, . - focus_bkt_lens_cb


/* Hook 1: CaptureService event loop at 0x40F6B470 (preimage: tbz w19, #1, #40)
 * Runs in CaptureService task context with no locks held. */
    .section .text.focus_bkt_hook_evt_loop, "ax", %progbits
    .balign 4
    .global focus_bkt_hook_evt_loop
    .type focus_bkt_hook_evt_loop, %function
focus_bkt_hook_evt_loop:
    LOAD_DATA x9
    ldp     w10, w11, [x9, #0x38]        /* w10 = move_pending, w11 = wake_pending */
    orr     w12, w10, w11
    cbz     w12, .Levt_orig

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
    ldr     w10, [x9, #0x38]             /* move_pending */
    cbz     w10, .Levt_chk_wake
    bl      focus_bkt_dispatch_move

.Levt_chk_wake:
    LOAD_DATA x9
    ldr     w10, [x9, #0x3C]             /* wake_pending */
    cbz     w10, .Levt_restore
    str     wzr, [x9, #0x3C]             /* wake_pending = 0 */
    dmb     ish

    ldr     w10, [x9, #0x2C]             /* gate_state */
    cmp     w10, #1
    b.ne    .Levt_restore

    /* If brake is active (burst_done != 0), poll cancel flag or 1.5s watchdog */
    ldr     w11, [x9, #0x28]             /* burst_done */
    cbnz    w11, .Levt_brake_poll

    /* Check lens_done || |pos - cur_target| <= 3 || 250ms move timeout */
    ldr     w11, [x9, #0x30]             /* lens_done */
    cbnz    w11, .Levt_chk_flash

    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w12, [x16]                   /* cur_pos */
    ldr     w13, [x9, #0x4C]             /* cur_target */
    subs    w12, w12, w13
    cneg    w12, w12, mi
    cmp     w12, #3
    b.le    .Levt_mark_lens_done

    mrs     x14, cntpct_el0
    ldr     x15, [x9, #0x58]             /* move_arm_t */
    sub     x14, x14, x15
    ldr     x15, [x9, #0x10]             /* cntfrq (1.0s) */
    lsr     x15, x15, #2                 /* 0.25s = 250ms */
    cmp     x14, x15
    b.hs    .Levt_lens_timeout

    /* Lens still moving after timer fired: re-arm 10ms poll timer */
    ldr     w16, [x9, #0xD20]
    cbz     w16, .Levt_lens_timeout
    mov     w1, #10
.Levt_rearm_timer:
    ldr     w16, [x9, #0xD24]
    cbnz    w16, .Levt_restore           /* timer already running */
    ldr     w16, [x9, #0x9C]
    add     w16, w16, #1
    str     w16, [x9, #0x9C]             /* poll_rearm_cnt++ */
    mov     w16, #1
    str     w16, [x9, #0xD24]
    dmb     ishst
    add     x0, x9, #0xD00
    bl      stock_timer_start
    b       .Levt_restore

.Levt_lens_timeout:
    ldr     w16, [x9, #0x70]
    add     w16, w16, #1
    str     w16, [x9, #0x70]             /* wdg_trip_cnt++ */
.Levt_mark_lens_done:
    mov     w11, #1
    str     w11, [x9, #0x30]             /* lens_done = 1 */
    dmb     ish
    b       .Levt_chk_flash

.Levt_brake_poll:
    /* Check CaptureService cancel/stop flag at 0x0A03BC2AC1 */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x2ac1
    ldrb    w12, [x16]
    cmp     w12, #1
    b.eq    .Levt_wake_barrier

    /* Check 1.5s brake watchdog from last_arm_t */
    mrs     x14, cntpct_el0
    ldr     x15, [x9, #0x50]             /* last_arm_t */
    sub     x14, x14, x15
    ldr     x15, [x9, #0x10]             /* cntfrq */
    add     x15, x15, x15, lsr #1        /* 1.5s */
    cmp     x14, x15
    b.hs    .Levt_wake_barrier

    /* Still braked: re-arm 50ms poll timer */
    ldr     w16, [x9, #0xD20]            /* timer_inited */
    cbz     w16, .Levt_wake_barrier
    mov     w1, #50
    b       .Levt_rearm_timer

.Levt_chk_flash:
    ldr     w11, [x9, #0x34]             /* flash_done */
    cbz     w11, .Levt_restore

.Levt_wake_barrier:
    mov     w10, #2
    str     w10, [x9, #0x2C]             /* gate_state = 2 (WOKEN) */
    dmb     ishst

    movz    x0, #0x5c30
    movk    x0, #0x40f8, lsl #16         /* 0x40F85C30 */
    add     x1, sp, #160                 /* &zero */
    mov     w2, #4
    mov     x3, xzr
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
    .size focus_bkt_hook_evt_loop, . - focus_bkt_hook_evt_loop


/* Hook 2: ReleaseStateControl at 0x40FDB664 (preimage: mov x23, #0x674)
 * Fires once per burst release start; resets any stale bracket state so Frame 1 is always clean. */
    .section .text.focus_bkt_hook_rel_ctrl, "ax", %progbits
    .balign 4
    .global focus_bkt_hook_rel_ctrl
    .type focus_bkt_hook_rel_ctrl, %function
focus_bkt_hook_rel_ctrl:
    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    mrs     x10, cntpct_el0
    ldr     w16, [x9, #0x98]
    add     w16, w16, #1
    str     w16, [x9, #0x98]             /* rel_ctrl_cnt++ */

    ldr     w12, [x9, #0x04]             /* cfg_mode */
    cbz     w12, .Lrel_done

    /* Reset burst state cleanly for new shutter release */
    stp     xzr, xzr, [x9, #0x20]        /* bkt_active, shot_idx, burst_done, gate_state */
    stp     xzr, xzr, [x9, #0x30]        /* lens_done, flash_done, move_pending, wake_pending */
    dmb     ishst

    mov     w11, #5                      /* tag = 5 (rel_ctrl) */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x7b08
    ldr     w13, [x16]                   /* a1 = rel_mode */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w14, [x16]                   /* a2 = pos */
    ldr     w15, [x9, #0x08]             /* a3 = cfg_step_idx */
    ldr     w8,  [x9, #0x0C]             /* a4 = cfg_delay_idx */
    bl      focus_bkt_log

.Lrel_done:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
    mov     x23, #0x674                  /* original instruction at 0x40FDB664 */
    b       stock_rel_ctrl_next
    .size focus_bkt_hook_rel_ctrl, . - focus_bkt_hook_rel_ctrl


/* Hook 3: FSM2 state write at 0x40F8A39C (preimage: str w22, [x24])
 * Live: x24 = &fsm2_state (holds old_state), w22 = new_state.
 * Note: mutex x20 is still held here; do ZERO external calls — only update state flags! */
    .section .text.focus_bkt_hook_fsm2, "ax", %progbits
    .balign 4
    .global focus_bkt_hook_fsm2
    .type focus_bkt_hook_fsm2, %function
focus_bkt_hook_fsm2:
    cbnz    w22, .Lfsm2_orig             /* fast path: only care about new_state == 0 */
    ldr     w16, [x24]                   /* old_state */
    cmp     w16, #6
    b.ne    .Lfsm2_orig                  /* only care about 6 -> 0 */

    stp     x8,  x9,  [sp, #-96]!
    stp     x10, x11, [sp, #16]
    stp     x12, x13, [sp, #32]
    stp     x14, x15, [sp, #48]
    stp     x16, x17, [sp, #64]
    str     x30,      [sp, #80]

    LOAD_DATA x9
    ldr     w12, [x9, #0x04]             /* cfg_mode */
    cbz     w12, .Lfsm2_restore
    ldr     w12, [x9, #0x20]             /* bkt_active */
    cbz     w12, .Lfsm2_restore
    ldr     w12, [x9, #0x28]             /* burst_done */
    cbnz    w12, .Lfsm2_restore

    mrs     x10, cntpct_el0
    ldr     w12, [x9, #0x24]             /* shot_idx */
    add     w12, w12, #1
    str     w12, [x9, #0x24]             /* shot_idx++ (1, 2, or 3) */

    cmp     w12, #3
    b.hs    .Lfsm2_brake

    /* shot_idx == 1 or 2: schedule next focus move (target_1 or target_2) */
    add     x16, x9, #0x40
    ldr     w13, [x16, w12, uxtw #2]     /* next_target = target[shot_idx] */
    str     w13, [x9, #0x4C]             /* cur_target */
    str     wzr, [x9, #0x30]             /* lens_done = 0 */
    str     wzr, [x9, #0x34]             /* flash_done = 0 */
    str     x10, [x9, #0x58]             /* move_arm_t */
    mov     w14, #1
    str     w14, [x9, #0x38]             /* move_pending = 1 */
    dmb     ishst
    b       .Lfsm2_log

.Lfsm2_brake:
    /* shot_idx >= 3: all 3 shots exposed & read out; engage brake */
    mov     w13, #0
    mov     w14, #1
    str     w14, [x9, #0x28]             /* burst_done = 1 */
    str     x10, [x9, #0x50]             /* last_arm_t = now (brake watchdog) */
    dmb     ishst

.Lfsm2_log:
    mov     w11, #2                      /* tag = 2 (fsm2_6_0) */
    /* w12 = new shot_idx, w13 = next_target (or 0 on brake) */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w14, [x16]                   /* a2 = cur_pos */
    ldr     w15, [x9, #0x28]             /* a3 = burst_done */
    ldr     w8,  [x9, #0x38]             /* a4 = move_pending */
    bl      focus_bkt_log

.Lfsm2_restore:
    ldr     x30,      [sp, #80]
    ldp     x16, x17, [sp, #64]
    ldp     x14, x15, [sp, #48]
    ldp     x12, x13, [sp, #32]
    ldp     x10, x11, [sp, #16]
    ldp     x8,  x9,  [sp], #96
.Lfsm2_orig:
    str     w22, [x24]                   /* original instruction at 0x40F8A39C */
    b       stock_fsm2_next
    .size focus_bkt_hook_fsm2, . - focus_bkt_hook_fsm2


/* Hook 4: Non-blocking Barrier Gate at 0x40F86B34 (preimage: bics wzr, w8, w28)
 * Controls Frame 1 passthrough, Frame 2/3 dual-condition wait (lens_done && flash_done),
 * and Frame 4+ burst brake. */
    .section .text.focus_bkt_hook_barrier, "ax", %progbits
    .balign 4
    .global focus_bkt_hook_barrier
    .type focus_bkt_hook_barrier, %function
focus_bkt_hook_barrier:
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
    ldr     w10, [x9, #0x04]             /* cfg_mode */
    cbz     w10, .Lbar_restore_pass
    mrs     x10, cntpct_el0

    /* 1. Check CaptureService cancel/stop flag at 0x0A03BC2AC1 (shutter released) */
    LOAD_ADDR64 x16, 0x0a, 0x03bc, 0x2ac1
    ldrb    w16, [x16]
    cmp     w16, #1
    b.eq    .Lbar_cancel_pass

    /* 2. Check burst_done brake (Frame 4+ blocked until shutter release or 1.5s watchdog) */
    ldr     w16, [x9, #0x28]
    cbnz    w16, .Lbar_brake

    /* 3. Check bkt_active: if 0, this is Frame 1 -> latch P0, compute [P0, P0+s, P0-s], PASS immediately */
    ldr     w16, [x9, #0x20]
    cbnz    w16, .Lbar_f2_f3

    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w13, [x16]                   /* w13 = P0 */
    ldr     w14, [x9, #0x08]             /* cfg_step_idx (0..3) */
    adr     x16, .Lstep_lut
    ldr     w15, [x16, w14, uxtw #2]     /* step */

    add     w16, w13, w15                /* P0 + step */
    sub     w17, w13, w15                /* P0 - step */
    str     w13, [x9, #0x40]             /* target_0 = P0 */
    str     w16, [x9, #0x44]             /* target_1 = P0 + step */
    str     w17, [x9, #0x48]             /* target_2 = P0 - step */
    str     w13, [x9, #0x4C]             /* cur_target = P0 */
    str     w13, [x9, #0x80]             /* last_p0 */

    mov     w16, #1
    str     w16, [x9, #0x20]             /* bkt_active = 1 */
    str     wzr, [x9, #0x24]             /* shot_idx = 0 */
    str     wzr, [x9, #0x28]             /* burst_done = 0 */
    str     wzr, [x9, #0x2C]             /* gate_state = 0 */
    str     w16, [x9, #0x30]             /* lens_done = 1 */
    str     w16, [x9, #0x34]             /* flash_done = 1 */
    str     wzr, [x9, #0x38]             /* move_pending = 0 */
    str     wzr, [x9, #0x3C]             /* wake_pending = 0 */
    ldr     w17, [x9, #0x60]
    add     w17, w17, #1
    str     w17, [x9, #0x60]             /* burst_cnt++ */
    dmb     ishst

    mov     w12, #1                      /* a0 = 1 (PASS_F1) */
    mov     w14, w15                     /* a2 = step */
    mov     w15, #0                      /* a3 = shot_idx */
    mov     w8,  w13                     /* a4 = P0 */
    b       .Lbar_do_log_pass

.Lbar_f2_f3:
    /* Flush move_pending if barrier arrived before evt_loop */
    ldr     w16, [x9, #0x38]
    cbz     w16, .Lbar_chk_woken
    bl      focus_bkt_dispatch_move
    LOAD_DATA x9
    mrs     x10, cntpct_el0

.Lbar_chk_woken:
    ldr     w16, [x9, #0x2C]             /* gate_state: 0=IDLE, 1=WAITING, 2=WOKEN */
    cmp     w16, #2
    b.eq    .Lbar_woken_pass

    /* Check if both lens_done (or encoder within 3 steps) AND flash_done are already true */
    ldr     w12, [x9, #0x34]             /* flash_done */
    cbz     w12, .Lbar_need_wait
    ldr     w13, [x9, #0x30]             /* lens_done */
    cbnz    w13, .Lbar_ready_pass
    LOAD_ADDR64 x17, 0x0a, 0x03b9, 0x84d8
    ldr     w13, [x17]                   /* cur_pos */
    ldr     w14, [x9, #0x4C]             /* cur_target */
    subs    w13, w13, w14
    cneg    w13, w13, mi
    cmp     w13, #3
    b.le    .Lbar_ready_pass

.Lbar_need_wait:
    cmp     w16, #1
    b.eq    .Lbar_waiting

    /* Transition gate_state 0 -> 1 (WAITING), then Dekker re-check */
    str     x10, [x9, #0x50]             /* last_arm_t */
    mov     w16, #1
    str     w16, [x9, #0x2C]             /* gate_state = 1 */
    dmb     ish

    ldr     w12, [x9, #0x34]             /* flash_done */
    ldr     w13, [x9, #0x30]             /* lens_done */
    and     w12, w12, w13
    cbnz    w12, .Lbar_ready_pass

    /* Ensure RTOS timer is running so evt_loop wakes to poll encoder/flash */
    ldr     w16, [x9, #0xD20]            /* timer_inited */
    cbz     w16, .Lbar_ready_pass        /* no timer available: never deadlock */
    ldr     w16, [x9, #0xD24]            /* timer_running */
    cbnz    w16, .Lbar_defer_log
    mov     w16, #1
    str     w16, [x9, #0xD24]
    dmb     ishst
    add     x0, x9, #0xD00
    mov     w1, #10
    bl      stock_timer_start
    LOAD_DATA x9
    mrs     x10, cntpct_el0

.Lbar_defer_log:
    ldr     w16, [x9, #0x74]
    add     w16, w16, #1
    str     w16, [x9, #0x74]             /* defer_cnt++ */

    mov     w11, #1                      /* tag = 1 (barrier) */
    mov     w12, #10                     /* a0 = 10 (DEFER) */
    ldr     w13, [x9, #0x24]             /* a1 = shot_idx */
    ldr     w14, [x9, #0x30]             /* a2 = lens_done */
    ldr     w15, [x9, #0x34]             /* a3 = flash_done */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = cur_pos */
    bl      focus_bkt_log
    b       .Lbar_restore_defer

.Lbar_waiting:
    /* Check 1.5s watchdog while waiting */
    ldr     x16, [x9, #0x50]
    sub     x14, x10, x16
    ldr     x16, [x9, #0x10]             /* cntfrq */
    add     x16, x16, x16, lsr #1        /* 1.5s */
    cmp     x14, x16
    b.lo    .Lbar_restore_defer

    ldr     w16, [x9, #0x70]
    add     w16, w16, #1
    str     w16, [x9, #0x70]             /* wdg_trip_cnt++ */
    str     wzr, [x9, #0x2C]             /* gate_state = 0 */
    mov     w16, #1
    str     w16, [x9, #0x30]             /* lens_done = 1 */
    str     w16, [x9, #0x34]             /* flash_done = 1 */
    str     wzr, [x9, #0x3C]             /* wake_pending = 0 */
    dmb     ishst
    ldr     w16, [x9, #0xD20]
    cbz     w16, .Lbar_wdg_log
    add     x0, x9, #0xD00
    bl      stock_timer_stop
    LOAD_DATA x9
    str     wzr, [x9, #0xD24]
    mrs     x10, cntpct_el0
.Lbar_wdg_log:
    mov     w12, #4                      /* a0 = 4 (PASS_WDG) */
    ldr     w13, [x9, #0x24]             /* a1 = shot_idx */
    ldr     w15, [x9, #0x4C]             /* a3 = cur_target */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = cur_pos */
    b       .Lbar_do_log_pass

.Lbar_brake:
    /* Brake active after F3: defer until cancel==1 or 1.5s watchdog.
     * Keep a 50ms RTOS poll timer armed so CaptureService never deadlocks. */
    ldr     w16, [x9, #0x2C]             /* gate_state */
    cmp     w16, #2
    b.eq    .Lbar_brake_pass
    ldr     x16, [x9, #0x50]
    sub     x14, x10, x16
    ldr     x16, [x9, #0x10]
    add     x16, x16, x16, lsr #1
    cmp     x14, x16
    b.hs    .Lbar_brake_pass

    ldr     w16, [x9, #0xD20]            /* timer_inited */
    cbz     w16, .Lbar_brake_pass        /* no timer: never deadlock */
    mov     w16, #1
    str     w16, [x9, #0x2C]             /* gate_state = 1 (WAITING) */
    dmb     ish
    ldr     w16, [x9, #0xD24]            /* timer_running */
    cbnz    w16, .Lbar_restore_defer
    mov     w16, #1
    str     w16, [x9, #0xD24]
    dmb     ishst
    add     x0, x9, #0xD00
    mov     w1, #50
    bl      stock_timer_start
    b       .Lbar_restore_defer

.Lbar_brake_pass:
    /* Brake woken or watchdog expired -> stop timer if running, reset state, and pass */
    ldr     w17, [x9, #0xD20]
    ldr     w16, [x9, #0xD24]
    stp     xzr, xzr, [x9, #0x20]
    stp     xzr, xzr, [x9, #0x30]
    str     wzr, [x9, #0xD24]
    dmb     ishst
    cbz     w17, .Lbar_brake_log
    cbz     w16, .Lbar_brake_log
    add     x0, x9, #0xD00
    bl      stock_timer_stop
    LOAD_DATA x9
    mrs     x10, cntpct_el0
.Lbar_brake_log:
    mov     w12, #5                      /* a0 = 5 (PASS_BRAKE_WDG) */
    mov     w13, #3
    mov     w15, #0
    mov     w8,  #0
    b       .Lbar_do_log_pass

.Lbar_cancel_pass:
    ldr     w16, [x9, #0x7C]
    add     w16, w16, #1
    str     w16, [x9, #0x7C]             /* cancel_cnt++ */
    ldr     w17, [x9, #0xD20]
    ldr     w16, [x9, #0xD24]
    stp     xzr, xzr, [x9, #0x20]        /* reset bkt_active..gate_state */
    stp     xzr, xzr, [x9, #0x30]        /* reset lens_done..wake_pending */
    str     wzr, [x9, #0xD24]
    dmb     ishst
    cbz     w17, .Lbar_cancel_log
    cbz     w16, .Lbar_cancel_log
    add     x0, x9, #0xD00
    bl      stock_timer_stop
    LOAD_DATA x9
    mrs     x10, cntpct_el0
.Lbar_cancel_log:
    mov     w12, #3                      /* a0 = 3 (PASS_CANCEL) */
    mov     w13, #0
    mov     w14, #0
    mov     w15, #0
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = cur_pos */
    b       .Lbar_do_log_pass

.Lbar_woken_pass:
    str     wzr, [x9, #0x2C]             /* gate_state = 0 */
    dmb     ishst
    ldr     x16, [x9, #0x50]
    sub     x14, x10, x16                /* a2 = wait_ticks */
    mov     w12, #2                      /* a0 = 2 (PASS_WOKEN) */
    ldr     w13, [x9, #0x24]             /* a1 = shot_idx */
    ldr     w15, [x9, #0x4C]             /* a3 = cur_target */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = cur_pos */
    b       .Lbar_do_log_pass

.Lbar_ready_pass:
    str     wzr, [x9, #0x2C]             /* gate_state = 0 */
    dmb     ishst
    mov     w12, #6                      /* a0 = 6 (PASS_READY) */
    ldr     w13, [x9, #0x24]             /* a1 = shot_idx */
    mov     w14, #0
    ldr     w15, [x9, #0x4C]             /* a3 = cur_target */
    LOAD_ADDR64 x16, 0x0a, 0x03b9, 0x84d8
    ldr     w8,  [x16]                   /* a4 = cur_pos */

.Lbar_do_log_pass:
    mov     w11, #1                      /* tag = 1 (barrier) */
    bl      focus_bkt_log

.Lbar_restore_pass:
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
.Lbar_orig_pass:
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

    .balign 4
.Lstep_lut:
    .word   15, 30, 60, 120
    .size focus_bkt_hook_barrier, . - focus_bkt_hook_barrier