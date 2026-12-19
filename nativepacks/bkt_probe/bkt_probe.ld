/* SPDX-License-Identifier: GPL-3.0-only */
/* bkt_probe Stage 1.5 native component: fixed placement inside slot 0x409D0000.
 *
 * Page 0 (0x409D0000, EXEC): init entry, cfg setter, 6 Stage 1.5 telemetry/gate hooks.
 * Page 1 (0x409D1000, WRITE): telemetry header (+0x000..+0x0FF) + 64-entry ring (+0x100..+0xCFF).
 */
ENTRY(bkt_probe_init)
stock_cap_state_next   = 0x40F77008;
stock_hook494_next     = 0x40F77498;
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
stock_lens_cmd_next    = 0x4106B258;
stock_lens_cb_next     = 0x4106B264;
stock_unlock_next      = 0x41068A40;
stock_fsm2_next        = 0x40F8A3A0;
SECTIONS
{
    . = 0x409D0000;
    .text.bkt_probe_init : { *(.text.bkt_probe_init) }
    . = 0x409D0100;
    .text.bkt_probe_set_cfg : { *(.text.bkt_probe_set_cfg) }
    . = 0x409D0180;
    .text.bkt_probe_log : { *(.text.bkt_probe_log) }
    . = 0x409D0240;
    .text.bkt_probe_hook_cap_state : { *(.text.bkt_probe_hook_cap_state) }
    . = 0x409D0400;
    .text.bkt_probe_hook_494 : { *(.text.bkt_probe_hook_494) }
    . = 0x409D0500;
    .text.bkt_probe_timer_cb : { *(.text.bkt_probe_timer_cb) }
    . = 0x409D0540;
    .text.bkt_probe_hook_evt_loop : { *(.text.bkt_probe_hook_evt_loop) }
    . = 0x409D0680;
    .text.bkt_probe_hook_rel_ctrl : { *(.text.bkt_probe_hook_rel_ctrl) }
    . = 0x409D0780;
    .text.bkt_probe_hook_lens_cmd : { *(.text.bkt_probe_hook_lens_cmd) }
    . = 0x409D08C0;
    .text.bkt_probe_hook_lens_cb : { *(.text.bkt_probe_hook_lens_cb) }
    . = 0x409D0A00;
    .text.bkt_probe_hook_unlock : { *(.text.bkt_probe_hook_unlock) }
    . = 0x409D0B00;
    .text.bkt_probe_hook_fsm2 : { *(.text.bkt_probe_hook_fsm2) }
    . = 0x409D0C40;
    .text.bkt_probe_hook_onvd : { *(.text.bkt_probe_hook_onvd) }
    /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.eh_frame) }
}