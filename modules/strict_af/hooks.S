/* SPDX-License-Identifier: GPL-3.0-only */
/* AArch64 hook trampolines for Z8 C:3.11 Strict Focus Confirm.
 * Zero motor writes (Gate 6G-3); all C handlers compiled with -mgeneral-regs-only.
 * saf_state layout (at 0x40BC3000):
 *   +0x00: magic ("SAF1")
 *   +0x04: mode (0=Off, 1=True Green, 2=45MP Strict)
 *   +0x08: active_mode (0 when stopped/off, else mode)
 *   +0x10: cdaf_cleared
 *   +0x14: grade3_gated
 */
.text

.macro save_callers
    sub sp, sp, #176
    stp x0, x1, [sp]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x9, [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x30, [sp, #144]
    mrs x16, nzcv
    str x16, [sp, #160]
.endm

.macro restore_callers
    ldr x16, [sp, #160]
    msr nzcv, x16
    ldp x0, x1, [sp]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x9, [sp, #64]
    ldp x10, x11, [sp, #80]
    ldp x12, x13, [sp, #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x30, [sp, #144]
    add sp, sp, #176
.endm

/* Hook 1 @ 0x40DAFFD0: replaces `ldrh w8, [x8, #0x200]` (0x79440108).
 * Fixes 16-bit milli-Hz FPS wrap at >= 65.536 fps. Preserves all regs & NZCV. */
.global saf_hook_fps1
saf_hook_fps1:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Lfps1_stock
    ldp x16, x17, [sp], #16
    ldr w8, [x8, #0x200]
    b saf_hook1_resume
.Lfps1_stock:
    ldp x16, x17, [sp], #16
    ldrh w8, [x8, #0x200]
    b saf_hook1_resume

/* Hook 2 @ 0x40DB0370: replaces `ldrh w13, [x10, #0x200]` (0x7944014d).
 * Fixes AF-C vote FPS wrap at >= 65.536 fps. Preserves all regs & NZCV. */
.global saf_hook_fps2
saf_hook_fps2:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Lfps2_stock
    ldp x16, x17, [sp], #16
    ldr w13, [x10, #0x200]
    b saf_hook2_resume
.Lfps2_stock:
    ldp x16, x17, [sp], #16
    ldrh w13, [x10, #0x200]
    b saf_hook2_resume

/* Hook 3 @ 0x40DB02C8: replaces `orr w10, wzr, #0x2` (0x321f03ea).
 * Stops AF-S stop-down CDAF recheck failure from forcing green. Preserves NZCV. */
.global saf_hook_cdaf_recheck
saf_hook_cdaf_recheck:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Lcdaf_stock
    ldr w17, [x16, #0x10]
    add w17, w17, #1
    str w17, [x16, #0x10]
    ldp x16, x17, [sp], #16
    mov w10, wzr
    b saf_hook3_resume
.Lcdaf_stock:
    ldp x16, x17, [sp], #16
    orr w10, wzr, #0x2
    b saf_hook3_resume

/* Hook 4 @ 0x40DB03D8: replaces `csel w12, w12, w15, eq` (0x1a8f018c).
 * Caps AF-C hold window (default 3 frames) and clears latch in 1 frame on >600 px
 * Manhattan box jump across Subject rect (0x0A03BB7850) / FP rect (0x0A03BB75C0). */
.global saf_hook_vote_win
saf_hook_vote_win:
    csel w12, w12, w15, eq
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Lwin_stock
    ldp x16, x17, [sp], #16
    save_callers
    mov w0, w12
    mov w1, w11
    mov x2, x10
    mov x3, x9
    bl fx_saf_vote_win
    mov w0, w0
    str x0, [sp, #96]
    restore_callers
    b saf_hook4_resume
.Lwin_stock:
    ldp x16, x17, [sp], #16
    b saf_hook4_resume

/* Hook 5 @ 0x40DB042C: replaces `csel w12, wzr, w12, lo` (0x1a8c33ec) and covers
 * `0x40DB0430: ccmp w11, #2, #2, lo` (0x7a423962), resuming at 0x40DB0434.
 * Rejects cnt_in == cnt_out tie as green (lo -> ls) while keeping out_transitions aligned. */
.global saf_hook_tie_reject
saf_hook_tie_reject:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Ltie_stock
    ldp x16, x17, [sp], #16
    csel w12, wzr, w12, ls
    ccmp w11, #0x2, #0x2, ls
    b saf_hook5_resume
.Ltie_stock:
    ldp x16, x17, [sp], #16
    csel w12, wzr, w12, lo
    ccmp w11, #0x2, #0x2, lo
    b saf_hook5_resume

/* Hook 6 @ 0x40E2D590: replaces `b.eq 0x40e2d620` (0x54000480).
 * Prevents Grade-3 no-signal frames from bypassing a1 Focus Priority. */
.global saf_hook_grade3_a1
saf_hook_grade3_a1:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cbz w17, .Lg3_stock
    b.ne .Lg3_no_bump
    ldr w17, [x16, #0x14]
    add w17, w17, #1
    str w17, [x16, #0x14]
.Lg3_no_bump:
    ldp x16, x17, [sp], #16
    b saf_hook6_resume
.Lg3_stock:
    ldp x16, x17, [sp], #16
    b.ne .Lg3_stock_not_taken
    b saf_hook6_stock_taken
.Lg3_stock_not_taken:
    b saf_hook6_resume

/* Hook 7 @ 0x40E2D6A4: replaces `str w10, [x26, #0x14]` (0xb900174a).
 * 45MP Strict only (active_mode == 2): display-only AF-C gate requiring
 * |defocus| <= (thr * strict_scale) >> 7 (default 0.50x), restoring `cmp w8, #7`. */
.global saf_hook_defocus_gate
saf_hook_defocus_gate:
    stp x16, x17, [sp, #-16]!
    adrp x16, saf_state
    add x16, x16, :lo12:saf_state
    ldr w17, [x16, #0x08]
    cmp w17, #2
    b.ne .Lgate_pass
    ldp x16, x17, [sp], #16
    save_callers
    mov w0, w10
    mov w1, w9
    mov x2, x19
    bl fx_saf_defocus_gate
    mov w0, w0
    str x0, [sp, #80]
    restore_callers
    str w10, [x26, #0x14]
    cmp w8, #0x7
    b saf_hook7_resume
.Lgate_pass:
    ldp x16, x17, [sp], #16
    str w10, [x26, #0x14]
    cmp w8, #0x7
    b saf_hook7_resume