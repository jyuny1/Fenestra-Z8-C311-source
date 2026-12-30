/* SPDX-License-Identifier: GPL-3.0-only */
/* AArch64 hook trampolines for Z8 C:3.11 Shadow Gap Fix.
 * All C handlers are compiled with -mgeneral-regs-only so SIMD/FP regs
 * are untouched; save_callers preserves x0-x18, x30, and NZCV. */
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
    mrs x9, nzcv
    str x9, [sp, #160]
.endm

.macro restore_callers
    ldr x9, [sp, #160]
    msr nzcv, x9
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

/* Hook 1 @ 0x4116ed24: replaces `stp d1, d0, [x8]` (0x6d000101).
 * x0 = ppc_ctx, x8 = cra_buf (0x0a049713c0). */
.global sgf_hook_ppc_gain
sgf_hook_ppc_gain:
    stp d1, d0, [x8]
    save_callers
    mov x1, x8
    bl fx_sgf_hook_ppc_gain
    restore_callers
    b sgf_hook1_resume

/* Hook 2 @ 0x4116ed54: replaces `ldr w9, [x0]` (0xb9400009) at function entry.
 * x0 = ppc_ctx. If C handler returns non-zero, early-return w0 = 0. */
.global sgf_hook_cra_write
sgf_hook_cra_write:
    save_callers
    bl fx_sgf_hook_cra_write
    cbnz w0, .Lsgf_hook2_early_ret
    restore_callers
    ldr w9, [x0]
    b sgf_hook2_resume
.Lsgf_hook2_early_ret:
    restore_callers
    mov w0, wzr
    ret

/* Hook 3 @ 0x4113da10: replaces `bl 0x4113d444` (0x97fffe8d).
 * x1 = calibration table struct pointer. */
.global sgf_hook_calib_table
sgf_hook_calib_table:
    stp x19, x30, [sp, #-16]!
    mov x19, x1
    bl sgf_stock_calib_fn
    save_callers
    mov x0, x19
    bl fx_sgf_hook_calib_table
    restore_callers
    ldp x19, x30, [sp], #16
    ret

/* Hook 4 @ 0x40ea7a30: replaces `mov w8, #1` (0x320003e8).
 * x20 = EXIF/MakerNote WB struct (+0x5708 = R u16, +0x570a = B u16). */
.global sgf_hook_wb_a
sgf_hook_wb_a:
    save_callers
    mov x0, x20
    mov w1, #0
    bl fx_sgf_hook_wb
    restore_callers
    mov w8, #1
    b sgf_hook4_resume

/* Hook 5 @ 0x40ea7ae0: replaces `mov w8, #1` (0x320003e8). */
.global sgf_hook_wb_b
sgf_hook_wb_b:
    save_callers
    mov x0, x20
    mov w1, #1
    bl fx_sgf_hook_wb
    restore_callers
    mov w8, #1
    b sgf_hook5_resume

/* Hook 6 @ 0x4116d0f0: replaces `mov w0, wzr` (0x2a1f03e0).
 * x0 = ppc_ctx, x10 = HW pre-gain block pointer (+0x2 = enable byte). */
.global sgf_hook_hw_bypass
sgf_hook_hw_bypass:
    save_callers
    mov x1, x10
    bl fx_sgf_hook_hw_bypass
    restore_callers
    mov w0, wzr
    b sgf_hook6_resume