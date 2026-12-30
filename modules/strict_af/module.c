/* SPDX-License-Identifier: GPL-3.0-only */
/* Strict Focus Confirm frontend: Z8 Fenestra menu (Off / True Green / 45MP Strict)
 * plus live counters and last observed AF-C defocus / threshold. */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"

#define SAF_DATA_ADDR   UINT64_C(0x40BC3000)
#define SAF_SET_ADDR    UINT64_C(0x40BC0100)
#define SAF_MAGIC       UINT32_C(0x31464153) /* "SAF1" */

enum {
    SAF_PAGE       = 1u,
    SAF_ROW_MODE   = 2u,
    SAF_ROW_STATUS = 3u,
    SAF_ROW_DEFOC  = 4u,
};

enum {
    CONFIGURE,
    DECLARE_DATA, DECLARE_SET,
    OPEN_DATA, OPEN_SET,
    PAGE, READ_DATA,
    ROW_MODE, ROW_STATUS, ROW_DEFOC, POLL, WRITE,
};

static const FxBindingInfo data_binding_info = {
    .name = "strict_af.data", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
    .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
    .bytes = 128u, .address = SAF_DATA_ADDR,
};
static const FxBindingInfo set_binding_info = {
    .name = "strict_af.set", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_AAPCS64,
    .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
    .bytes = 0u, .address = SAF_SET_ADDR,
};

static FxSdkClient client;
static uint32_t stage, unavailable;
static uint32_t mode_val, shown_mode, rev_mode, pick_mode;
static uint32_t status_pending, status_shown;
static uint32_t defoc_pending, defoc_shown;
static uint32_t win_cnt, jmp_cnt, g3_cnt, gate_cnt;
static int32_t  last_def, last_thr;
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

static uint32_t append_s32_um(char *out, uint32_t at, uint32_t cap, int32_t q8) {
    if (q8 == INT32_C(0x7FFFFFFF) || q8 == (-INT32_C(0x7FFFFFFF) - 1)) {
        return append_str(out, at, cap, "--");
    }
    uint32_t mag;
    if (q8 < 0) {
        at = append_str(out, at, cap, "-");
        mag = (uint32_t)(-q8);
    } else {
        mag = (uint32_t)q8;
    }
    at = append_u32(out, at, cap, mag >> 8);
    return append_str(out, at, cap, "um");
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
    at = append_str(out, at, FX_UI_TEXT, "W=");
    at = append_u32(out, at, FX_UI_TEXT, win_cnt);
    at = append_str(out, at, FX_UI_TEXT, " J=");
    at = append_u32(out, at, FX_UI_TEXT, jmp_cnt);
    at = append_str(out, at, FX_UI_TEXT, " G3=");
    at = append_u32(out, at, FX_UI_TEXT, g3_cnt);
    at = append_str(out, at, FX_UI_TEXT, " 45M=");
    at = append_u32(out, at, FX_UI_TEXT, gate_cnt);
}

static void format_defoc(char out[FX_UI_TEXT]) {
    uint32_t at = 0u;
    out[0] = 0;
    if (unavailable) {
        copy_text(out, "--", FX_UI_TEXT);
        return;
    }
    at = append_str(out, at, FX_UI_TEXT, "d=");
    at = append_s32_um(out, at, FX_UI_TEXT, last_def);
    at = append_str(out, at, FX_UI_TEXT, " t=");
    at = append_s32_um(out, at, FX_UI_TEXT, last_thr);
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
            defoc_pending = 1u;
            stage = ROW_MODE;
        } else if (result != FX_OK) {
            return result;
        } else if (r->bytes < 128u) {
            return FX_INTEGRITY;
        } else {
            const uint8_t *buf = (const uint8_t *)r->data;
            if (read_u32_le(buf + 0x00) != SAF_MAGIC) {
                unavailable = 1u;
                status_pending = 1u;
                defoc_pending = 1u;
            } else {
                uint32_t nm   = read_u32_le(buf + 0x04);
                uint32_t ng3  = read_u32_le(buf + 0x14);
                uint32_t nwin = read_u32_le(buf + 0x18);
                uint32_t njmp = read_u32_le(buf + 0x1C);
                uint32_t ngt  = read_u32_le(buf + 0x20);
                int32_t  ndef = (int32_t)read_u32_le(buf + 0x28);
                int32_t  nthr = (int32_t)read_u32_le(buf + 0x2C);

                mode_val = nm <= 2u ? nm : 1u;
                if (!status_shown || nwin != win_cnt || njmp != jmp_cnt ||
                    ng3 != g3_cnt || ngt != gate_cnt) {
                    status_pending = 1u;
                }
                if (!defoc_shown || ndef != last_def || nthr != last_thr) {
                    defoc_pending = 1u;
                }
                win_cnt  = nwin;
                jmp_cnt  = njmp;
                g3_cnt   = ng3;
                gate_cnt = ngt;
                last_def = ndef;
                last_thr = nthr;
            }
            stage = ROW_MODE;
        }
    } else if (stage == ROW_MODE) {
        if (result != FX_OK) return result;
        shown_mode = mode_val + 1u;
        rev_mode = (uint32_t)r->value[0];
        stage = status_pending ? ROW_STATUS : (defoc_pending ? ROW_DEFOC : POLL);
    } else if (stage == ROW_STATUS) {
        if (result != FX_OK) return result;
        status_pending = 0u;
        status_shown = 1u;
        stage = defoc_pending ? ROW_DEFOC : POLL;
    } else if (stage == ROW_DEFOC) {
        if (result != FX_OK) return result;
        defoc_pending = 0u;
        defoc_shown = 1u;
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
        if (ev.event == FX_INPUT_CHANGE && ev.control == SAF_ROW_MODE && ev.value <= 2u) {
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
        stage = status_pending ? ROW_STATUS : (defoc_pending ? ROW_DEFOC : POLL);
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
        .id = stage == PAGE ? SAF_PAGE
            : stage == ROW_MODE ? SAF_ROW_MODE
            : stage == ROW_STATUS ? SAF_ROW_STATUS
            : SAF_ROW_DEFOC,
        .parent = stage == PAGE ? 0u : SAF_PAGE,
        .flags = FX_UI_VISIBLE,
    };
    if (stage == PAGE) {
        c.kind = FX_UI_PAGE;
        c.flags |= FX_UI_ENABLED;
        text(c.label, "Strict Focus");
    } else if (stage == ROW_MODE) {
        c.kind = FX_UI_CHOICE;
        c.value = mode_val;
        if (!unavailable) c.flags |= FX_UI_ENABLED;
        text(c.label, "Mode");
        c.option_count = 3u;
        text(c.options[0], "Off");
        text(c.options[1], "True Green");
        text(c.options[2], "45MP Strict");
    } else if (stage == ROW_STATUS) {
        c.kind = FX_UI_ACTION;
        text(c.label, "Counters");
        format_status(c.text);
    } else {
        c.kind = FX_UI_ACTION;
        text(c.label, "Last AF-C");
        format_defoc(c.text);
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