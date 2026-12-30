/* SPDX-License-Identifier: GPL-3.0-only */
ENTRY(fx_native_pack_entry)
PHDRS {
    code PT_LOAD FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    state PT_LOAD FLAGS(6);
#ifdef SGF_FXLOG
    fxlog PT_LOAD FLAGS(6);
#endif
}
SECTIONS {
    .text 0x40BB0000 : {
        *(.text.entry)
        . = 0x40BB0100;
        *(.text.set_mode)
        . = ALIGN(16);
        *(.text*)
    } :code
    ASSERT(SIZEOF(.text) > 0 && SIZEOF(.text) <= 8192, "shadow_gap_fix .text exceeds 2 pages")

    .rodata 0x40BB2000 : {
        *(.rodata*)
    } :rodata
    ASSERT(SIZEOF(.rodata) > 0 && SIZEOF(.rodata) <= 4096, "shadow_gap_fix .rodata exceeds 1 page")

    .data 0x40BB3000 : {
        KEEP(*(.sgf.state))
        *(.data*)
        *(.bss*)
    } :state
    ASSERT(SIZEOF(.data) > 0 && SIZEOF(.data) <= 4096, "shadow_gap_fix .data exceeds 1 page")

#ifdef SGF_FXLOG
    .fxlog 0x40BB4000 : {
        *(.fxlog.rw)
    } :fxlog
    ASSERT(SIZEOF(.fxlog) > 0 && SIZEOF(.fxlog) <= 4096, "shadow_gap_fix .fxlog exceeds 1 page")
#endif

    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}