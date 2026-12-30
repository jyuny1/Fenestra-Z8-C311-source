/* SPDX-License-Identifier: GPL-3.0-only */
/* Shadow Gap Fix frontend: Z8 Fenestra menu (OFF / Unity 1.0x / Equalize WB / HW Bypass)
 * plus live hook counters and last captured pre-gain values. */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"

#define SGF_DATA_ADDR   UINT64_C(0x40BB3000)
#define SGF_SET_ADDR    UINT64_C(0x40BB0100)
#define SGF_MAGIC       UINT32_C(0x31464753) /* "SGF1" */

enum {
    SGF_PAGE       = 1u,
    SGF_ROW_MODE   = 2u,
    SGF_ROW_STATUS = 3u,
    SGF_ROW_GAIN   = 4u,
};

enum {
    CONFIGURE,
    DECLARE_DATA, DECLARE_SET,
    OPEN_DATA, OPEN_SET,
    PAGE, READ_DATA,
    ROW_MODE, ROW_STATUS, ROW_GAIN, POLL, WRITE,
};

static const FxBindingInfo data_binding_info = {
    .name = "shadow_gap_fix.data", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 128u, .address = SGF_DATA_ADDR,
};
static const FxBindingInfo set_binding_info = {
    .name = "shadow_gap_fix.set", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_AAPCS64,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u, .address = SGF_SET_ADDR,
};

static FxSdkClient client;
static uint32_t stage, unavailable;
static uint32_t mode_val, shown_mode, rev_mode, pick_mode;
static uint32_t status_pending, status_shown;
static uint32_t gain_pending, gain_shown;
static uint32_t h1_cnt, h2_cnt, wb_cnt, h6_cnt;
static uint32_t g_r, g_gr, g_gb, g_b;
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
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && at + 1u < cap) { out[at++] = tmp[--n]; }
    out[at] = 0;
    return at;
}

static uint32_t append_hex16(char *out, uint32_t at, uint32_t cap, uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    for (int shift = 12; shift >= 0; shift -= 4) {
        if (at + 1u >= cap) break;
        out[at++] = hex[(v >> shift) & 0xfu];
    }
    out[at] = 0;
    return at;
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void format_status(char out[FX_UI_TEXT]) {
    uint32_t at = 0u;
    out[0] = 0;
    if (unavailable) {
        copy_text(out, "Native offline", FX_UI_TEXT);
        return;
    }
    at = append_str(out, at, FX_UI_TEXT, "H1=");
    at = append_u32(out, at, FX_UI_TEXT, h1_cnt);
    at = append_str(out, at, FX_UI_TEXT, " H2=");
    at = append_u32(out, at, FX_UI_TEXT, h2_cnt);
    at = append_str(out, at, FX_UI_TEXT, " WB=");
    at = append_u32(out, at, FX_UI_TEXT, wb_cnt);
    at = append_str(out, at, FX_UI_TEXT, " BYP=");
    at = append_u32(out, at, FX_UI_TEXT, h6_cnt);
}

static void format_gain(char out[FX_UI_TEXT]) {
    uint32_t at = 0u;
    out[0] = 0;
    if (unavailable) {
        copy_text(out, "--", FX_UI_TEXT);
        return;
    }
    at = append_hex16(out, at, FX_UI_TEXT, g_r);
    at = append_str(out, at, FX_UI_TEXT, "/");
    at = append_hex16(out, at, FX_UI_TEXT, g_gr);
    at = append_str(out, at, FX_UI_TEXT, "/");
    at = append_hex16(out, at, FX_UI_TEXT, g_gb);
    at = append_str(out, at, FX_UI_TEXT, "/");
    at = append_hex16(out, at, FX_UI_TEXT, g_b);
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
        if (refused(result)) {
            unavailable = 1u;
            status_pending = 1u;
            gain_pending = 1u;
            stage = ROW_MODE;
        } else if (result != FX_OK) {
            return result;
        } else if (r->bytes < 128u) {
            return FX_INTEGRITY;
        } else {
            const uint8_t *buf = (const uint8_t *)r->data;
            if (read_u32_le(buf + 0x00) != SGF_MAGIC) {
                unavailable = 1u;
                status_pending = 1u;
                gain_pending = 1u;
            } else {
                uint32_t nm = read_u32_le(buf + 0x04);
                uint32_t nr = read_u32_le(buf + 0x10);
                uint32_t ngr = read_u32_le(buf + 0x14);
                uint32_t ngb = read_u32_le(buf + 0x18);
                uint32_t nb = read_u32_le(buf + 0x1C);
                uint32_t n1 = read_u32_le(buf + 0x28);
                uint32_t n2 = read_u32_le(buf + 0x30);
                uint32_t nwb = read_u32_le(buf + 0x3C) + read_u32_le(buf + 0x40);
                uint32_t n6 = read_u32_le(buf + 0x44);

                mode_val = nm <= 3u ? nm : 3u;
                if (!status_shown || n1 != h1_cnt || n2 != h2_cnt ||
                    nwb != wb_cnt || n6 != h6_cnt) {
                    status_pending = 1u;
                }
                if (!gain_shown || nr != g_r || ngr != g_gr ||
                    ngb != g_gb || nb != g_b) {
                    gain_pending = 1u;
                }
                h1_cnt = n1;
                h2_cnt = n2;
                wb_cnt = nwb;
                h6_cnt = n6;
                g_r = nr;
                g_gr = ngr;
                g_gb = ngb;
                g_b = nb;
            }
            stage = ROW_MODE;
        }
    } else if (stage == ROW_MODE) {
        if (result != FX_OK) return result;
        shown_mode = mode_val + 1u;
        rev_mode = (uint32_t)r->value[0];
        stage = status_pending ? ROW_STATUS : (gain_pending ? ROW_GAIN : POLL);
    } else if (stage == ROW_STATUS) {
        if (result != FX_OK) return result;
        status_pending = 0u;
        status_shown = 1u;
        stage = gain_pending ? ROW_GAIN : POLL;
    } else if (stage == ROW_GAIN) {
        if (result != FX_OK) return result;
        gain_pending = 0u;
        gain_shown = 1u;
        stage = POLL;
    } else if (stage == POLL) {
        if (result == FX_EMPTY) {
            if (!unavailable) stage = READ_DATA;
            return FX_OK;
        }
        if (result != FX_OK) return result;
        if (r->bytes == 0u) return FX_OK;
        if (r->bytes != sizeof(FxUiEvent)) return FX_INTEGRITY;
        FxUiEvent ev;
        memcpy(&ev, r->data, sizeof(ev));
        if (unavailable) return FX_OK;
        if (ev.event == FX_INPUT_FOCUS) {
            stage = READ_DATA;
            return FX_OK;
        }
        if (ev.event == FX_INPUT_CHANGE && ev.control == SGF_ROW_MODE && ev.value <= 3u) {
            if (ev.reserved == rev_mode && ev.value != mode_val) {
                pick_mode = ev.value;
                stage = WRITE;
            } else {
                shown_mode = 0u;
                stage = ROW_MODE;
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
    if (stage == ROW_MODE && shown_mode == mode_val + 1u) {
        stage = status_pending ? ROW_STATUS : (gain_pending ? ROW_GAIN : POLL);
    }

    if (stage == CONFIGURE) return fx_sdk_lifecycle(&client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);
    if (stage == DECLARE_DATA) return fx_sdk_declare(&client, api, &data_binding_info);
    if (stage == DECLARE_SET) return fx_sdk_declare(&client, api, &set_binding_info);
    if (stage == OPEN_DATA) return fx_sdk_open(&client, api, data_binding_info.name, 1u);
    if (stage == OPEN_SET) return fx_sdk_open(&client, api, set_binding_info.name, 1u);
    if (stage == READ_DATA) return fx_sdk_platform(&client, api, FX_BIND_COPY, data_lease, 0u, 128u, 0, 0u);
    if (stage == POLL) return fx_sdk_events(&client, api);
    if (stage == WRITE) {
        FxNativeCallFrame frame;
        memset(&frame, 0, sizeof(frame));
        frame.abi = 1u;
        frame.bytes = sizeof(frame);
        frame.integer[0] = pick_mode;
        return fx_sdk_call_frame(&client, api, set_lease, &frame);
    }

    FxUiControl c = {
        .abi = 1u, .bytes = sizeof(c),
        .id = stage == PAGE ? SGF_PAGE
            : stage == ROW_MODE ? SGF_ROW_MODE
            : stage == ROW_STATUS ? SGF_ROW_STATUS
            : SGF_ROW_GAIN,
        .parent = stage == PAGE ? 0u : SGF_PAGE,
        .flags = FX_UI_VISIBLE,
    };
    if (stage == PAGE) {
        c.kind = FX_UI_PAGE;
        c.flags |= FX_UI_ENABLED;
        text(c.label, "Shadow Gap Fix");
    } else if (stage == ROW_MODE) {
        c.kind = FX_UI_CHOICE;
        c.value = mode_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Mode");
        c.option_count = 4u;
        text(c.options[0], "OFF");
        text(c.options[1], "Unity 1.0x");
        text(c.options[2], "Equalize WB");
        text(c.options[3], "HW Bypass");
    } else if (stage == ROW_STATUS) {
        c.kind = FX_UI_ACTION;
        text(c.label, "Status");
        format_status(c.text);
    } else {
        c.kind = FX_UI_ACTION;
        text(c.label, "Last Gain");
        format_gain(c.text);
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