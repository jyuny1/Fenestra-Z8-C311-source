/* SPDX-License-Identifier: GPL-3.0-only */
/* focus_bkt v1 frontend: Z8 Fenestra menu for Blackwater 3-Shot Focus Bracket
 * (Mode: OFF / 3-Shot, Step: 15/30/60/120, Flash Delay: 0/50/100/150 ms, live telemetry). */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"

#define FBKT_DATA_ADDR   UINT64_C(0x409E1000)
#define FBKT_SET_ADDR    UINT64_C(0x409E0100)
#define FBKT_MARKER      UINT32_C(0x46424B31) /* "FBK1" */

enum {
    FBKT_PAGE       = 1u,
    FBKT_ROW_MODE   = 2u,
    FBKT_ROW_STEP   = 3u,
    FBKT_ROW_DELAY  = 4u,
    FBKT_STATUS     = 5u
};

enum {
    CONFIGURE,
    DECLARE_DATA, DECLARE_SET,
    OPEN_DATA, OPEN_SET,
    PAGE, READ_DATA,
    ROW_MODE, ROW_STEP, ROW_DELAY, STATUS, POLL, WRITE
};

static const FxBindingInfo data_binding_info = {
    .name = "focus_bkt.data", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 160u, .address = FBKT_DATA_ADDR
};
static const FxBindingInfo set_binding_info = {
    .name = "focus_bkt.set", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_AAPCS64,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u, .address = FBKT_SET_ADDR
};

static FxSdkClient client;
static uint32_t stage, unavailable;
static uint32_t mode_val, step_val, delay_val;
static uint32_t shown_mode, shown_step, shown_delay;
static uint32_t rev_mode, rev_step, rev_delay;
static uint32_t pick_mode, pick_step, pick_delay;
static uint32_t status_pending, status_shown;
static uint32_t burst_cnt, move_cnt, cb_cnt, cmd_fail_cnt, wdg_trip_cnt;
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
    at = append_str(out, at, 128u, "B=");
    at = append_u32(out, at, 128u, burst_cnt);
    at = append_str(out, at, 128u, " M=");
    at = append_u32(out, at, 128u, move_cnt);
    at = append_str(out, at, 128u, " CB=");
    at = append_u32(out, at, 128u, cb_cnt);
    at = append_str(out, at, 128u, " W=");
    at = append_u32(out, at, 128u, wdg_trip_cnt);
    at = append_str(out, at, 128u, " F=");
    at = append_u32(out, at, 128u, cmd_fail_cnt);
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
        stage = unavailable ? ROW_MODE : READ_DATA;
    } else if (stage == READ_DATA) {
        if (refused(result)) { unavailable = 1u; status_pending = 1u; stage = ROW_MODE; }
        else if (result != FX_OK) return result;
        else if (r->bytes < 160u) return FX_INTEGRITY;
        else {
            const uint8_t *buf = (const uint8_t *)r->data;
            if (read_u32_le(buf + 0x00) != FBKT_MARKER) {
                unavailable = 1u;
                status_pending = 1u;
            } else {
                uint32_t nm = read_u32_le(buf + 0x04);
                uint32_t ns = read_u32_le(buf + 0x08);
                uint32_t nd = read_u32_le(buf + 0x0C);
                uint32_t nb = read_u32_le(buf + 0x60);
                uint32_t mv = read_u32_le(buf + 0x64);
                uint32_t cb = read_u32_le(buf + 0x68);
                uint32_t fl = read_u32_le(buf + 0x6C);
                uint32_t wg = read_u32_le(buf + 0x70);
                mode_val  = nm <= 1u ? nm : 0u;
                step_val  = ns <= 3u ? ns : 1u;
                delay_val = nd <= 3u ? nd : 1u;
                if (!status_shown || nb != burst_cnt || mv != move_cnt ||
                    cb != cb_cnt || fl != cmd_fail_cnt || wg != wdg_trip_cnt) {
                    status_pending = 1u;
                }
                burst_cnt = nb;
                move_cnt = mv;
                cb_cnt = cb;
                cmd_fail_cnt = fl;
                wdg_trip_cnt = wg;
            }
            stage = ROW_MODE;
        }
    } else if (stage == ROW_MODE) {
        if (result != FX_OK) return result;
        shown_mode = mode_val + 1u;
        rev_mode = (uint32_t)r->value[0];
        stage = ROW_STEP;
    } else if (stage == ROW_STEP) {
        if (result != FX_OK) return result;
        shown_step = step_val + 1u;
        rev_step = (uint32_t)r->value[0];
        stage = ROW_DELAY;
    } else if (stage == ROW_DELAY) {
        if (result != FX_OK) return result;
        shown_delay = delay_val + 1u;
        rev_delay = (uint32_t)r->value[0];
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
        if (event.event == FX_INPUT_CHANGE) {
            pick_mode = mode_val;
            pick_step = step_val;
            pick_delay = delay_val;
            if (event.control == FBKT_ROW_MODE && event.value <= 1u) {
                if (event.reserved == rev_mode && event.value != mode_val) {
                    pick_mode = event.value;
                    stage = WRITE;
                } else { shown_mode = 0u; stage = ROW_MODE; }
            } else if (event.control == FBKT_ROW_STEP && event.value <= 3u) {
                if (event.reserved == rev_step && event.value != step_val) {
                    pick_step = event.value;
                    stage = WRITE;
                } else { shown_step = 0u; stage = ROW_STEP; }
            } else if (event.control == FBKT_ROW_DELAY && event.value <= 3u) {
                if (event.reserved == rev_delay && event.value != delay_val) {
                    pick_delay = event.value;
                    stage = WRITE;
                } else { shown_delay = 0u; stage = ROW_DELAY; }
            }
        }
    } else if (stage == WRITE) {
        if (refused(result)) { unavailable = 1u; stage = ROW_MODE; }
        else if (result != FX_OK) return result;
        else if (r->bytes != sizeof(FxNativeCallFrame)) return FX_INTEGRITY;
        else stage = READ_DATA;
    } else {
        return FX_STATE;
    }
    return FX_OK;
}

static FxResult submit(const FxServiceModule *api) {
    if (stage == ROW_MODE && shown_mode == mode_val + 1u) stage = ROW_STEP;
    if (stage == ROW_STEP && shown_step == step_val + 1u) stage = ROW_DELAY;
    if (stage == ROW_DELAY && shown_delay == delay_val + 1u) stage = status_pending ? STATUS : POLL;

    if (stage == CONFIGURE) return fx_sdk_lifecycle(&client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);
    if (stage == DECLARE_DATA) return fx_sdk_declare(&client, api, &data_binding_info);
    if (stage == DECLARE_SET) return fx_sdk_declare(&client, api, &set_binding_info);
    if (stage == OPEN_DATA) return fx_sdk_open(&client, api, data_binding_info.name, 1u);
    if (stage == OPEN_SET) return fx_sdk_open(&client, api, set_binding_info.name, 1u);
    if (stage == READ_DATA) return fx_sdk_platform(&client, api, FX_BIND_COPY, data_lease, 0u, 160u, 0, 0u);
    if (stage == POLL) return fx_sdk_events(&client, api);
    if (stage == WRITE) {
        FxNativeCallFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.abi = 1u;
        frame.bytes = sizeof(frame);
        frame.integer[0] = pick_mode;
        frame.integer[1] = pick_step;
        frame.integer[2] = pick_delay;
        frame.integer[3] = 0u;
        return fx_sdk_call_frame(&client, api, set_lease, &frame);
    }

    FxUiControl c = {
        .abi = 1u, .bytes = sizeof(c),
        .id = stage == PAGE ? FBKT_PAGE
            : stage == ROW_MODE ? FBKT_ROW_MODE
            : stage == ROW_STEP ? FBKT_ROW_STEP
            : stage == ROW_DELAY ? FBKT_ROW_DELAY
            : FBKT_STATUS,
        .parent = stage == PAGE ? 0u : FBKT_PAGE,
        .flags = FX_UI_VISIBLE
    };
    if (stage == PAGE) {
        c.kind = FX_UI_PAGE;
        c.flags |= FX_UI_ENABLED;
        text(c.label, "Focus Bkt v1");
    } else if (stage == ROW_MODE) {
        c.kind = FX_UI_CHOICE;
        c.value = mode_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Blackwater Bkt");
        c.option_count = 2u;
        text(c.options[0], "OFF");
        text(c.options[1], "3-Shot 0/+/-");
    } else if (stage == ROW_STEP) {
        c.kind = FX_UI_CHOICE;
        c.value = step_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Focus Step");
        c.option_count = 4u;
        text(c.options[0], "15");
        text(c.options[1], "30");
        text(c.options[2], "60");
        text(c.options[3], "120");
    } else if (stage == ROW_DELAY) {
        c.kind = FX_UI_CHOICE;
        c.value = delay_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Flash Delay");
        c.option_count = 4u;
        text(c.options[0], "0 ms");
        text(c.options[1], "50 ms");
        text(c.options[2], "100 ms");
        text(c.options[3], "150 ms");
    } else {
        c.kind = FX_UI_ACTION;
        text(c.label, "Status");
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