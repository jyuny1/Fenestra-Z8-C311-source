/* SPDX-License-Identifier: GPL-3.0-only */
/* focus_bkt v1 native component: fixed placement inside slot 0x409E0000.
 *
 * Page 0 (0x409E0000, EXEC): init entry, cfg setter, helpers, 4 CaptureService hooks,
 *                            RTOS alarm timer callback, and LensSequencer cmd 0x10 callback.
 * Page 1 (0x409E1000, WRITE): config/state/telemetry header (+0x000..+0x0FF),
 *                             64-entry ring (+0x100..+0x8FF), RTOS timer state (+0xD00..+0xD3F).
 */
ENTRY(focus_bkt_init)
stock_barrier_pass     = 0x40F86B3C;
stock_barrier_defer    = 0x40F8832C;
stock_evt_loop_next    = 0x40F6B474;
stock_evt_loop_skip1   = 0x40F6B498;
stock_evt_flg_set      = 0x40C002A0;
stock_timer_init       = 0x40D2B7DC;
stock_timer_start      = 0x40D2B84C;
stock_timer_stop       = 0x40D2B88C;
stock_post_async_msg   = 0x40F70320;
stock_rel_ctrl_next    = 0x40FDB668;
stock_fsm2_next        = 0x40F8A3A0;
stock_lens_drive_pos   = 0x41067BB0;

SECTIONS
{
    . = 0x409E0000;
    .text.focus_bkt_init : { *(.text.focus_bkt_init) }
    . = 0x409E0100;
    .text.focus_bkt_set_cfg : { *(.text.focus_bkt_set_cfg) }
    . = 0x409E0180;
    .text.focus_bkt_log : { *(.text.focus_bkt_log) }
    . = 0x409E0200;
    .text.focus_bkt_dispatch_move : { *(.text.focus_bkt_dispatch_move) }
    . = 0x409E0400;
    .text.focus_bkt_timer_cb : { *(.text.focus_bkt_timer_cb) }
    . = 0x409E0480;
    .text.focus_bkt_lens_cb : { *(.text.focus_bkt_lens_cb) }
    . = 0x409E05C0;
    .text.focus_bkt_hook_evt_loop : { *(.text.focus_bkt_hook_evt_loop) }
    . = 0x409E0780;
    .text.focus_bkt_hook_rel_ctrl : { *(.text.focus_bkt_hook_rel_ctrl) }
    . = 0x409E0860;
    .text.focus_bkt_hook_fsm2 : { *(.text.focus_bkt_hook_fsm2) }
    . = 0x409E0980;
    .text.focus_bkt_hook_barrier : { *(.text.focus_bkt_hook_barrier) }
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame) }
}