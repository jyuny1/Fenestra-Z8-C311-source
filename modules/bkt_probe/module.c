/* SPDX-License-Identifier: GPL-3.0-only */
/* Stage 1.5 bkt_probe frontend: minimal Z8 Fenestra menu for Arrival Gate
 * Vd delay toggle (OFF / 1 Vd / 2 Vd / 3 Vd) and live telemetry summary. */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"

#define PROBE_DATA_ADDR  UINT64_C(0x409D1000)
#define PROBE_SET_ADDR   UINT64_C(0x409D0100)
#define PROBE_MARKER     UINT32_C(0x50524231) /* "PRB1" */

enum {
    PROBE_PAGE = 1u,
    PROBE_ROW_DELAY = 2u,
    PROBE_STATUS = 3u
};

enum {
    CONFIGURE,
    DECLARE_DATA, DECLARE_SET,
    OPEN_DATA, OPEN_SET,
    PAGE, READ_DATA,
    ROW, STATUS, POLL, WRITE
};

static const FxBindingInfo data_binding_info = {
    .name = "bkt_probe.data", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 240u, .address = PROBE_DATA_ADDR
};
static const FxBindingInfo set_binding_info = {
    .name = "bkt_probe.set", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_AAPCS64,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u, .address = PROBE_SET_ADDR
};

static FxSdkClient client;
static uint32_t stage, unavailable, delay_val, shown_delay, status_pending, status_shown;
static uint32_t pick_value, revision;
static uint32_t ring_head, unlock_cnt, fsm2_cnt, onvd_defer_cnt, rel_ctrl_cnt, last_rel_mode;
static uint64_t data_lease, set_lease;

static void copy_text(char *out, const char *in, uint32_t bytes) {
    uint32_t i = 0u;
    while (i + 1u < bytes && in[i]) { out[i] = in[i]; ++i; }
    out[i] = 0;
}
#define text(out, in) copy_text(out, in, (uint32_t)sizeof(out))

static uint32_t append_str(char *out, uint32_t at, uint32_t cap, const char *in) {
    uint32_t i = 0u;
    while (at + 1u < cap && in[i]) { out[at++] = in[i++]; }
    out[at] = 0;
    return at;
}

static uint32_t append_u32(char *out, uint32_t at, uint32_t cap, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) { tmp[n++] = '0'; }
    else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && at + 1u < cap) { out[at++] = tmp[--n]; }
    out[at] = 0;
    return at;
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void status_text(char out[128]) {
    uint32_t at = 0u;
    out[0] = 0;
    if (unavailable) {
        copy_text(out, "Native offline", 128u);
        return;
    }
    at = append_str(out, at, 128u, "E=");
    at = append_u32(out, at, 128u, ring_head);
    at = append_str(out, at, 128u, " U=");
    at = append_u32(out, at, 128u, unlock_cnt);
    at = append_str(out, at, 128u, " F=");
    at = append_u32(out, at, 128u, fsm2_cnt);
    at = append_str(out, at, 128u, " D=");
    at = append_u32(out, at, 128u, onvd_defer_cnt);
    at = append_str(out, at, 128u, " R=");
    at = append_u32(out, at, 128u, rel_ctrl_cnt);
    at = append_str(out, at, 128u, " M=");
    at = append_u32(out, at, 128u, last_rel_mode);
}

static int refused(FxResult r) {
    return r == FX_CAPABILITY || r == FX_STATE;
}

static FxResult take(const FxServiceReply *r) {
    FxResult result = (FxResult)r->result;
    if (stage == CONFIGURE) {
        if (result != FX_OK && result != FX_STATE) return result;
        stage = DECLARE_DATA;
    } else if (stage == DECLARE_DATA) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else stage = DECLARE_SET;
    } else if (stage == DECLARE_SET) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else stage = OPEN_DATA;
    } else if (stage == OPEN_DATA) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else if (!r->value[0] || r->value[1] != FX_BIND_TABLE || r->value[2] != FX_CALL_BYTES) return FX_INTEGRITY;
        else { data_lease = r->value[0]; stage = OPEN_SET; }
    } else if (stage == OPEN_SET) {
        if (refused(result)) { unavailable = 1u; stage = PAGE; }
        else if (result != FX_OK) return result;
        else if (!r->value[0] || r->value[1] != FX_BIND_FUNCTION || r->value[2] != FX_CALL_AAPCS64) return FX_INTEGRITY;
        else { set_lease = r->value[0]; stage = PAGE; }
    } else if (stage == PAGE) {
        if (result != FX_OK) return result;
        stage = unavailable ? ROW : READ_DATA;
    } else if (stage == READ_DATA) {
        if (refused(result)) { unavailable = 1u; status_pending = 1u; stage = ROW; }
        else if (result != FX_OK) return result;
        else if (r->bytes < 240u) return FX_INTEGRITY;
        else {
            const uint8_t *buf = (const uint8_t *)r->data;
            if (read_u32_le(buf + 0x00) != PROBE_MARKER) {
                unavailable = 1u;
                status_pending = 1u;
            } else {
                uint32_t d = read_u32_le(buf + 0x04);
                uint32_t n_delay = d <= 3u ? d : 0u;
                uint32_t n_head = read_u32_le(buf + 0x08);
                uint32_t n_unlock = read_u32_le(buf + 0xB4);
                uint32_t n_fsm2 = read_u32_le(buf + 0xC0);
                uint32_t n_defer = read_u32_le(buf + 0x7C);
                uint32_t n_rel = read_u32_le(buf + 0x8C);
                uint32_t n_mode = read_u32_le(buf + 0x90);
                if (!status_shown || n_head != ring_head || n_unlock != unlock_cnt ||
                    n_fsm2 != fsm2_cnt || n_defer != onvd_defer_cnt ||
                    n_rel != rel_ctrl_cnt || n_mode != last_rel_mode) {
                    status_pending = 1u;
                }
                delay_val = n_delay;
                ring_head = n_head;
                unlock_cnt = n_unlock;
                fsm2_cnt = n_fsm2;
                onvd_defer_cnt = n_defer;
                rel_ctrl_cnt = n_rel;
                last_rel_mode = n_mode;
            }
            stage = ROW;
        }
    } else if (stage == ROW) {
        if (result != FX_OK) return result;
        shown_delay = delay_val + 1u;
        revision = (uint32_t)r->value[0];
        stage = status_pending ? STATUS : POLL;
    } else if (stage == STATUS) {
        if (result != FX_OK) return result;
        status_pending = 0u;
        status_shown = 1u;
        stage = POLL;
    } else if (stage == POLL) {
        if (result == FX_EMPTY) {
            if (!unavailable) stage = READ_DATA;
            return FX_OK;
        }
        if (result != FX_OK) return result;
        if (r->bytes == 0u) return FX_OK;
        if (r->bytes != sizeof(FxUiEvent)) return FX_INTEGRITY;
        FxUiEvent event;
        memcpy(&event, r->data, sizeof(event));
        if (unavailable) return FX_OK;
        if (event.event == FX_INPUT_FOCUS) {
            stage = READ_DATA;
            return FX_OK;
        }
        if (event.event == FX_INPUT_CHANGE && event.control == PROBE_ROW_DELAY && event.value <= 3u) {
            if (event.reserved == revision && event.value != delay_val) {
                pick_value = event.value;
                stage = WRITE;
            } else {
                shown_delay = 0u;
                stage = ROW;
            }
        }
    } else if (stage == WRITE) {
        if (refused(result)) { unavailable = 1u; stage = ROW; }
        else if (result != FX_OK) return result;
        else if (r->bytes != sizeof(FxNativeCallFrame)) return FX_INTEGRITY;
        else stage = READ_DATA;
    } else {
        return FX_STATE;
    }
    return FX_OK;
}

static FxResult submit(const FxServiceModule *api) {
    if (stage == ROW && shown_delay == delay_val + 1u) {
        stage = status_pending ? STATUS : POLL;
    }
    if (stage == CONFIGURE) return fx_sdk_lifecycle(&client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);
    if (stage == DECLARE_DATA) return fx_sdk_declare(&client, api, &data_binding_info);
    if (stage == DECLARE_SET) return fx_sdk_declare(&client, api, &set_binding_info);
    if (stage == OPEN_DATA) return fx_sdk_open(&client, api, data_binding_info.name, 1u);
    if (stage == OPEN_SET) return fx_sdk_open(&client, api, set_binding_info.name, 1u);
    if (stage == READ_DATA) return fx_sdk_platform(&client, api, FX_BIND_COPY, data_lease, 0u, 240u, 0, 0u);
    if (stage == POLL) return fx_sdk_events(&client, api);
    if (stage == WRITE) {
        FxNativeCallFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.abi = 1u;
        frame.bytes = sizeof(frame);
        frame.integer[0] = pick_value;
        frame.integer[1] = 0u;
        return fx_sdk_call_frame(&client, api, set_lease, &frame);
    }
    FxUiControl c = {
        .abi = 1u, .bytes = sizeof(c),
        .id = stage == PAGE ? PROBE_PAGE
            : stage == ROW ? PROBE_ROW_DELAY
            : PROBE_STATUS,
        .parent = stage == PAGE ? 0u : PROBE_PAGE,
        .flags = FX_UI_VISIBLE
    };
    if (stage == PAGE) {
        c.kind = FX_UI_PAGE;
        c.flags |= FX_UI_ENABLED;
        text(c.label, "Bkt Probe 1.5e");
    } else if (stage == ROW) {
        c.kind = FX_UI_CHOICE;
        c.value = delay_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Barrier Delay");
        c.option_count = 4u;
        text(c.options[0], "OFF");
        text(c.options[1], "50 ms");
        text(c.options[2], "100 ms");
        text(c.options[3], "150 ms");
    } else {
        c.kind = FX_UI_ACTION;
        text(c.label, "Telemetry");
        status_text(c.text);
    }
    return fx_sdk_ui(&client, api, &c);
}

int fenestra_module_entry(const FxModuleServices *base) {
    if (!base || base->bytes != sizeof(FxServiceModule)) return 1;
    const FxServiceModule *api = (const FxServiceModule *)base;
    if (api->service_abi != FX_SERVICE_ABI) return 2;
    if (client.pending) {
        FxServiceReply reply;
        FxResult taken = fx_sdk_take(&client, api, &reply);
        if (taken == FX_BUSY) return 0;
        if (taken != FX_OK) return 3;
        FxResult handled = take(&reply);
        if (handled != FX_OK) return 4;
    }
    FxResult result = submit(api);
    return result == FX_OK || result == FX_BUSY ? 0 : 5;
}