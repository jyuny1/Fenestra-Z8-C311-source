/* SPDX-License-Identifier: GPL-3.0-only */
/* af_assist native component: fixed placement inside slot 0x409C0000.
 *
 * Page 0 (0x409C0000, EXEC): init entry, flag setter, peaking/dist hooks, 60mm limiter.
 * Page 1 (0x409C1000, WRITE): 64-byte runtime state (+0x00..+0x3f).
 */
ENTRY(af_assist_init)
stock_peak_fallthrough       = 0x40F09CF8;
stock_peak_allow             = 0x40F09D08;
stock_get_osd_state          = 0x4040A9F8;
stock_dist_show              = 0x404268B4;
stock_dist_skip              = 0x404267D8;
stock_bar_next               = 0x40425814;
stock_show_yes               = 0x40436758;
stock_show_no                = 0x404367CC;
stock_limit_soft_bounds_next = 0x40DF1FE0;
stock_limit_drive_clamp_next = 0x40DEF090;
stock_limit_cmd5_stop        = 0x40DEE000;
stock_limit_cmd5_next        = 0x40DEE0FC;
stock_limit_pdaf_next        = 0x4107A3E8;
stock_limit_caf_next         = 0x40DF224C;
stock_search_dir_next        = 0x40DCDF98;
stock_search_dir_tbz         = 0x40DCDFB8;
stock_dir_filter_use         = 0x40DD0100;
stock_dir_filter_fallback    = 0x40DD0110;
stock_fail_park_next         = 0x40DD0CE8;
stock_st5_es_mask_next       = 0x40DD41D4;
stock_st5_es_mask_skip       = 0x40DD41E4;
stock_st5_margin_next        = 0x40DD4550;
stock_st5_margin_stop        = 0x40DD45A8;
stock_defe5c                 = 0x40DEFE5C;
stock_st5_stop_next          = 0x40DD49E4;
stock_st5_stop_hit           = 0x40DD4A18;
stock_st4_dir_far            = 0x40DD0518;
stock_st4_dir_near           = 0x40DD0528;
stock_dof_cursor_next        = 0x403250C8;
stock_dof_text_next          = 0x4041DA9C;
stock_set_hud_text           = 0x4041F150;
stock_sw2_async              = 0x40FB875C;
stock_z50_lim_set_next       = 0x40DD5F74;
stock_z50_drive_next         = 0x40DEEC3C;
SECTIONS
{
    . = 0x409C0000;
    .text.af_assist_init : { *(.text.af_assist_init) }
    . = 0x409C00C0;
    .text.af_limit_hook_st5_margin : { *(.text.af_limit_hook_st5_margin) }
    . = 0x409C0100;
    .text.af_assist_set_flags : { *(.text.af_assist_set_flags) }
    . = 0x409C013C;
    .text.af_assist_hook_peaking : { *(.text.af_assist_hook_peaking) }
    . = 0x409C0158;
    .text.af_assist_hook_dist : { *(.text.af_assist_hook_dist) }
    . = 0x409C01B8;
    .text.af_assist_hook_bar : { *(.text.af_assist_hook_bar) }
    . = 0x409C0580;
    .text.af_limit_hook_st5_stop : { *(.text.af_limit_hook_st5_stop) }
    . = 0x409C05A8;
    .text.af_assist_hook_show : { *(.text.af_assist_hook_show) }
    . = 0x409C05E4;
    .text.af_dof_hook_cursor : { *(.text.af_dof_hook_cursor) }
    . = 0x409C0648;
    .text.af_limit_get_bounds : { *(.text.af_limit_get_bounds) }
    . = 0x409C06F0;
    .text.af_limit_hook_soft_bounds : { *(.text.af_limit_hook_soft_bounds) }
    . = 0x409C0718;
    .text.af_limit_hook_caf_min : { *(.text.af_limit_hook_caf_min) }
    . = 0x409C0738;
    .text.af_limit_hook_caf_max : { *(.text.af_limit_hook_caf_max) }
    . = 0x409C0758;
    .text.af_limit_hook_drive_clamp : { *(.text.af_limit_hook_drive_clamp) }
    . = 0x409C0784;
    .text.af_limit_hook_cmd5_gate : { *(.text.af_limit_hook_cmd5_gate) }
    . = 0x409C0824;
    .text.af_limit_hook_st4_dir : { *(.text.af_limit_hook_st4_dir) }
    . = 0x409C083C;
    .text.af_limit_hook_st5_es_mask : { *(.text.af_limit_hook_st5_es_mask) }
    . = 0x409C0850;
    .text.af_limit_hook_endstop_pdaf : { *(.text.af_limit_hook_endstop_pdaf) }
    . = 0x409C0950;
    .text.af_limit_hook_endstop_caf : { *(.text.af_limit_hook_endstop_caf) }
    . = 0x409C099C;
    .text.af_limit_hook_endstop_c0 : { *(.text.af_limit_hook_endstop_c0) }
    . = 0x409C0A40;
    .text.af_assist_get_profile : { *(.text.af_assist_get_profile) }
    . = 0x409C0BD0;
    .text.af_assist_815_uw : { *(.text.af_assist_815_uw) }
    . = 0x409C0DC0;
    .text.af_pdaf_dof_meter : { *(.text.af_pdaf_dof_meter) }
    . = 0x409C0E50;
    .text.af_60mm_z3_offset : { *(.text.af_60mm_z3_offset) }
    . = 0x409C0EC0;
    .text.af_limit_hook_search_dir : { *(.text.af_limit_hook_search_dir) }
    . = 0x409C0EF0;
    .text.af_limit_hook_dir_filter : { *(.text.af_limit_hook_dir_filter) }
    . = 0x409C0F40;
    .text.af_limit_hook_fail_park : { *(.text.af_limit_hook_fail_park) }
    . = 0x409C2000;
    .text.af_exec2 : { *(.text.af_exec2) }
    . = 0x409C3000;
    .text.af_exec3 : {
        *(.text.af_exec3)
        . = ALIGN(16);
        *(.text.af_z50mc_lim)
    }
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame) }
}