/* SPDX-License-Identifier: GPL-3.0-only */
/* Pure EL0 SDK AF Telemetry & 384x256 Preview Recorder for Nikon Z8 C 3.11.
 * Records 30 Hz PDAF / AF overlay / subject-box telemetry and 2-10 fps
 * 384x256 YUV420p preview frames into B:\FENESTRA\afrec_XXXX.z8t on the SD card.
 */
#include "fenestra_sdk.h"
#include "fenestra_memory.h"
#include "fenestra_machine.h"
#include "z8t_format.h"

/* Verified Z8 C3.11 RTOS virtual addresses */
#define ADDR_PDAF       UINT64_C(0x0A037DBF50) /* 8 x i32: defoc, target0, target1, ms0, pos, ms1, aux, status */
#define ADDR_OVERLAY    UINT64_C(0x0A03227C58) /* AF overlay & subject-box struct D (first 256 bytes) */
#define ADDR_RGBRING    UINT64_C(0x0A03BD4340) /* 6-slot 384x256 planar RGB ring table */
#define ADDR_DIST       UINT64_C(0x0A032CFF6C) /* Focus distance (mm, ft) */
#define ADDR_POS        UINT64_C(0x0A03B984D4) /* FLENGTH (u32, 1/256 mm), POS (i32) */
#define ADDR_CAPFLAG    UINT64_C(0x0A03BC2AC0) /* CaptureService flags (+1 = shutter/capture active) */
#define ADDR_SUBJ_SET   UINT64_C(0x0A03D48520) /* Subject detection setting */
#define ADDR_EXP_BLOCK  UINT64_C(0x0A03D7C6EC) /* DSID block: +0 exp_mode, +8 F-num, +0x24 Tv, +0xB8 release */
#define ADDR_AREA_BLOCK UINT64_C(0x0A03D7C8B4) /* +0 AF focus mode, +4 AF-area setting (0x2169) */
#define ADDR_MEMCPY     UINT64_C(0x4127A900)   /* Native memcpy */
#define ADDR_IMG_INVAL  UINT64_C(0x40D2B95C)   /* Native D-cache invalidate for ISP DMA planes */
#define PTR_LO          UINT64_C(0x0A00000000)
#define PTR_HI          UINT64_C(0x0A80000000)

enum {
    PREV_W = 384u,
    PREV_H = 256u,
    PREV_PLANE = PREV_W * PREV_H,                    /* 98,304 B */
    PREV_RGB_BYTES = PREV_PLANE * 3u,                /* 294,912 B */
    PREV_YUV_BYTES = PREV_PLANE + (PREV_PLANE / 2u), /* 147,456 B */
    YUV_SLICE_ROWS = 16u,
    NATIVE_BUF_BYTES = 327680u,                      /* 320 KiB >= 64 align + 0x80 + 294,912 */
    OFF_PATH = 0x000u,
    OFF_DONE = 0x040u,
    OFF_DATA = 0x080u,
    RING_SLOTS = 6u,
    RING_STRIDE = 0x1A0u,
    RING_BYTES = 0x9C8u,
    RING_DESC_OFF = 0x128u,
    RING_DESC_BYTES = 0x68u,
    SECTOR_BYTES = 512u,
    EXP_BLOCK_BYTES = 0xBCu,
    AF_DEBOUNCE_TICKS = 3u,
    MAX_OPEN_PROBES = 2048u,
    UI_REFRESH_MS = 350u
};

enum {
    MODE_OFF = 0u,
    MODE_AUTO = 1u,
    MODE_MANUAL = 2u
};

enum {
    FPS_OPT_5 = 0u,
    FPS_OPT_10 = 1u,
    FPS_OPT_2 = 2u,
    FPS_OPT_OFF = 3u
};

enum {
    TAIL_OPT_2S = 0u,
    TAIL_OPT_1S = 1u,
    TAIL_OPT_3S = 2u,
    TAIL_OPT_5S = 3u
};

enum {
    UI_PAGE = 1u,
    UI_MODE = 2u,
    UI_FPS = 3u,
    UI_TAIL = 4u,
    UI_STATUS = 5u,
    UI_LIVE = 6u,
    UI_CTRL_COUNT = 6u
};

enum {
    BI_MEMORY = 0u,
    BI_MACHINE,
    BI_SCHEDULE,
    BI_CARD_OPEN,
    BI_CARD_WRITE,
    BI_CARD_CLOSE,
    BI_COUNT
};

static const char *const builtin_names[BI_COUNT] = {
    "core.memory",
    "core.machine",
    "core.schedule",
    "camera.card.open",
    "camera.card.write",
    "camera.card.close"
};

enum {
    DI_PDAF = 0u,
    DI_OVERLAY,
    DI_RGBRING,
    DI_DIST,
    DI_POS,
    DI_CAP,
    DI_SUBJ,
    DI_AREA,
    DI_EXP,
    DI_MEMCPY,
    DI_INVAL,
    DI_COUNT
};

static const FxBindingInfo decls[DI_COUNT] = {
    [DI_PDAF] = {
        .name = "af_rec.pdaf", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 32u, .address = ADDR_PDAF
    },
    [DI_OVERLAY] = {
        .name = "af_rec.overlay", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 256u, .address = ADDR_OVERLAY
    },
    [DI_RGBRING] = {
        .name = "af_rec.rgbring", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = RING_BYTES, .address = ADDR_RGBRING
    },
    [DI_DIST] = {
        .name = "af_rec.dist", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 8u, .address = ADDR_DIST
    },
    [DI_POS] = {
        .name = "af_rec.pos", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 8u, .address = ADDR_POS
    },
    [DI_CAP] = {
        .name = "af_rec.cap", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 8u, .address = ADDR_CAPFLAG
    },
    [DI_SUBJ] = {
        .name = "af_rec.subj", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 4u, .address = ADDR_SUBJ_SET
    },
    [DI_AREA] = {
        .name = "af_rec.area", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = 8u, .address = ADDR_AREA_BLOCK
    },
    [DI_EXP] = {
        .name = "af_rec.exp", .kind = FX_BIND_TABLE, .abi = FX_CALL_BYTES,
        .version = 1u, .flags = FX_BIND_READ, .capabilities = FX_SDK_BINDING,
        .bytes = EXP_BLOCK_BYTES, .address = ADDR_EXP_BLOCK
    },
    [DI_MEMCPY] = {
        .name = "af_rec.memcpy", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_U64_8,
        .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
        .bytes = 0u,
        .original = {
            0x20u, 0x00u, 0x80u, 0xf9u, 0x24u, 0x00u, 0x02u, 0x8bu,
            0x05u, 0x00u, 0x02u, 0x8bu, 0x5fu, 0x40u, 0x00u, 0xf1u
        },
        .address = ADDR_MEMCPY
    },
    [DI_INVAL] = {
        .name = "af_rec.img_inval", .kind = FX_BIND_FUNCTION, .abi = FX_CALL_U64_8,
        .version = 1u, .flags = 0u, .capabilities = FX_SDK_NATIVE,
        .bytes = 0u,
        .original = {
            0xf5u, 0x53u, 0xbeu, 0xa9u, 0xf3u, 0x7bu, 0x01u, 0xa9u,
            0xf5u, 0x03u, 0x02u, 0x2au, 0xf3u, 0x03u, 0x01u, 0x2au
        },
        .address = ADDR_IMG_INVAL
    }
};

enum {
    ST_CONFIGURE = 0u,
    ST_OPEN_BUILTIN,
    ST_DECLARE,
    ST_OPEN_DECL,
    ST_ALLOC_MEM,
    ST_SCHED_INIT,
    ST_UI_SYNC,
    ST_POLL_EVENTS,
    ST_READ_PDAF,
    ST_READ_CAP,
    ST_READ_OVERLAY,
    ST_READ_DIST,
    ST_READ_POS,
    ST_READ_SUBJ,
    ST_READ_AREA,
    ST_READ_EXP,
    ST_OPEN_FILE,
    ST_OPEN_CLEAN_PATH,
    ST_OPEN_PROBE,
    ST_OPEN_PROBE_CLOSE,
    ST_OPEN_CREATE,
    ST_WRITE_STREAM,
    ST_WRITE_ZERO_DONE,
    ST_WRITE_CLEAN,
    ST_WRITE_CARD,
    ST_WRITE_READ_DONE,
    ST_READ_RGBDESC,
    ST_RGB_FID_PRE,
    ST_RGB_DESC,
    ST_RGB_INVAL,
    ST_COPY_PLANE,
    ST_RECHECK_RGBDESC,
    ST_PULL_RGB,
    ST_CONVERT_YUV,
    ST_CLOSE_FILE,
    ST_WAIT,
    ST_FAULT
};

static uint8_t g_rgb_buf[PREV_RGB_BYTES];
static uint8_t g_sector_carry[SECTOR_BYTES];
static uint8_t g_stream_buf[SECTOR_BYTES + sizeof(Z8tChunkHeader) + sizeof(Z8tFrameHeader) + PREV_YUV_BYTES];
static struct {
    FxSdkClient client;
    uint32_t stage;
    uint32_t next_after_write;
    uint32_t idx;

    uint64_t builtins[BI_COUNT];
    uint64_t decl_leases[DI_COUNT];
    uint64_t mem_handle;
    uint64_t native_buf_addr;
    uint32_t buf_base_off;
    uint64_t sched_ticket;

    /* User settings */
    uint32_t mode;
    uint32_t fps_opt;
    uint32_t tail_opt;
    uint32_t ui_dirty;
    uint32_t ui_idx;
    uint64_t last_ui_ms;

    /* Recording state */
    uint32_t recording;
    uint32_t rec_state;
    uint32_t file_open;
    int32_t  card_fd;
    int32_t  probe_fd;
    uint32_t card_wr;
    uint32_t file_seq;
    uint32_t open_probes;
    uint32_t telem_count;
    uint32_t frame_count;
    uint32_t torn_count;
    uint32_t err_code;
    uint32_t sd_failed;
    uint32_t prev_af_active;
    uint32_t prev_shutter;
    uint32_t seq_counter;
    uint64_t last_active_ms;
    uint64_t last_frame_ms;

    /* Pending 512B sector-aligned stream write */
    uint32_t sector_carry_len;
    uint32_t stream_len;
    uint32_t stream_off;
    uint32_t want_close_after_write;
    uint32_t af_debounce_cnt;

    /* Per-tick sampled snapshots */
    int32_t  pdaf[8];
    uint8_t  overlay[256];
    uint32_t dist_mm;
    uint32_t focal_length;
    int32_t  lens_pos_alt;
    uint8_t  shutter_flag;
    uint32_t subject_setting;
    uint32_t af_focus_mode;
    uint32_t af_area_setting;
    uint16_t fnumber_x100;
    int16_t  tv_apex_x192;
    uint8_t  exp_mode;
    uint8_t  release_mode;
    uint64_t rgb_ptrs[3];
    uint32_t cap_slot_off;
    uint32_t cap_frame_id;
    uint32_t cap_contiguous;
    uint32_t plane_idx;
    uint32_t frame_torn;
    uint64_t sample_time_ms;
    uint32_t yuv_row;
    uint32_t yuv_dst_off;

    /* Queued event after telemetry write */
    uint32_t pending_evt_kind;
    uint64_t pending_evt_aux;
} st;

/* ---- Minimal freestanding helpers ---- */

static void z_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (uint32_t i = 0u; i < n; ++i) p[i] = 0u;
}

static void z_copy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0u; i < n; ++i) d[i] = s[i];
}

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8u)
         | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
}

static int32_t rd_i32(const uint8_t *p) {
    return (int32_t)rd_u32(p);
}

static uint64_t rd_u64(const uint8_t *p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4u) << 32u);
}

static uint32_t str_append(char *dst, uint32_t pos, uint32_t cap, const char *src) {
    if (!cap) return 0u;
    while (*src && pos + 1u < cap) dst[pos++] = *src++;
    dst[pos] = '\0';
    return pos;
}

static uint32_t u32_append(char *dst, uint32_t pos, uint32_t cap, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) {
        tmp[n++] = '0';
    } else {
        while (v > 0u && n < 12u) {
            tmp[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && pos + 1u < cap) dst[pos++] = tmp[--n];
    if (cap) dst[pos] = '\0';
    return pos;
}

static uint32_t i32_append(char *dst, uint32_t pos, uint32_t cap, int32_t v) {
    if (v < 0) {
        if (pos + 1u < cap) dst[pos++] = '-';
        uint32_t mag = (uint32_t)(-(v + 1)) + 1u;
        return u32_append(dst, pos, cap, mag);
    }
    return u32_append(dst, pos, cap, (uint32_t)v);
}

static void format_filename(char *out, uint32_t cap, uint32_t seq) {
    uint32_t p = 0u;
    p = str_append(out, p, cap, "afrec_");
    uint32_t s = seq % 10000u;
    if (p + 5u < cap) {
        out[p++] = (char)('0' + ((s / 1000u) % 10u));
        out[p++] = (char)('0' + ((s / 100u) % 10u));
        out[p++] = (char)('0' + ((s / 10u) % 10u));
        out[p++] = (char)('0' + (s % 10u));
        out[p] = '\0';
    }
    (void)str_append(out, p, cap, ".z8t");
}

static uint32_t fps_value(void) {
    if (st.fps_opt == FPS_OPT_5) return 5u;
    if (st.fps_opt == FPS_OPT_10) return 10u;
    if (st.fps_opt == FPS_OPT_2) return 2u;
    return 0u;
}

static uint32_t frame_interval_ms(void) {
    if (st.fps_opt == FPS_OPT_5) return 200u;
    if (st.fps_opt == FPS_OPT_10) return 100u;
    if (st.fps_opt == FPS_OPT_2) return 500u;
    return 0u;
}

static uint64_t tail_duration_ms(void) {
    if (st.tail_opt == TAIL_OPT_1S) return 1000u;
    if (st.tail_opt == TAIL_OPT_3S) return 3000u;
    if (st.tail_opt == TAIL_OPT_5S) return 5000u;
    return 2000u;
}

static uint8_t clamp_u8(int32_t v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

/* Convert [y_start, min(y_start + y_rows, PREV_H)) rows of 384x256 planar RGB888 -> YUV420p */
static void rgb888p_to_yuv420p_slice(uint8_t *dst, uint32_t y_start, uint32_t y_rows) {
    const uint8_t *r_plane = g_rgb_buf;
    const uint8_t *g_plane = g_rgb_buf + PREV_PLANE;
    const uint8_t *b_plane = g_rgb_buf + (PREV_PLANE * 2u);
    uint8_t *y_plane = dst;
    uint8_t *u_plane = dst + PREV_PLANE;
    uint8_t *v_plane = u_plane + (PREV_PLANE / 4u);

    uint32_t y_end = (y_start < PREV_H)
                   ? ((y_rows <= PREV_H - y_start) ? (y_start + y_rows) : PREV_H)
                   : PREV_H;
    uint32_t uv_idx = (y_start >> 1u) * (PREV_W >> 1u);

    for (uint32_t y = y_start; y < y_end; y += 2u) {
        uint32_t row0 = y * PREV_W;
        uint32_t row1 = row0 + PREV_W;
        for (uint32_t x = 0u; x < PREV_W; x += 2u) {
            uint32_t i00 = row0 + x;
            uint32_t i01 = i00 + 1u;
            uint32_t i10 = row1 + x;
            uint32_t i11 = i10 + 1u;

            int32_t r00 = (int32_t)r_plane[i00];
            int32_t g00 = (int32_t)g_plane[i00];
            int32_t b00 = (int32_t)b_plane[i00];
            int32_t r01 = (int32_t)r_plane[i01];
            int32_t g01 = (int32_t)g_plane[i01];
            int32_t b01 = (int32_t)b_plane[i01];
            int32_t r10 = (int32_t)r_plane[i10];
            int32_t g10 = (int32_t)g_plane[i10];
            int32_t b10 = (int32_t)b_plane[i10];
            int32_t r11 = (int32_t)r_plane[i11];
            int32_t g11 = (int32_t)g_plane[i11];
            int32_t b11 = (int32_t)b_plane[i11];

            y_plane[i00] = clamp_u8((77 * r00 + 150 * g00 + 29 * b00) >> 8);
            y_plane[i01] = clamp_u8((77 * r01 + 150 * g01 + 29 * b01) >> 8);
            y_plane[i10] = clamp_u8((77 * r10 + 150 * g10 + 29 * b10) >> 8);
            y_plane[i11] = clamp_u8((77 * r11 + 150 * g11 + 29 * b11) >> 8);

            int32_t r = (r00 + r01 + r10 + r11) >> 2;
            int32_t g = (g00 + g01 + g10 + g11) >> 2;
            int32_t b = (b00 + b01 + b10 + b11) >> 2;
            int32_t u = ((-43 * r - 85 * g + 128 * b) >> 8) + 128;
            int32_t v = ((128 * r - 107 * g - 21 * b) >> 8) + 128;
            u_plane[uv_idx] = clamp_u8(u);
            v_plane[uv_idx] = clamp_u8(v);
            ++uv_idx;
        }
    }
}

/* ---- APEX F-number*100 helper (matches Nikon 1/3-stop scale) ---- */

static uint16_t apex_av_to_fnum_x100(uint32_t denom, int32_t numer) {
    /* Indexed by round(Av * 3): 0=f/1.0, 3=f/1.4, 6=f/2.0, ..., 36=f/64 */
    static const uint16_t lut[37] = {
         100u,  110u,  120u,  140u,  160u,  180u,
         200u,  220u,  250u,  280u,  320u,  350u,
         400u,  450u,  500u,  560u,  630u,  710u,
         800u,  900u, 1000u, 1100u, 1300u, 1400u,
        1600u, 1800u, 2000u, 2200u, 2500u, 2900u,
        3200u, 3600u, 4000u, 4500u, 5100u, 5700u,
        6400u
    };
    if (denom == 0u || numer < 0) return 0u;
    int64_t scaled = ((int64_t)numer * 3 + (int64_t)(denom / 2u)) / (int64_t)denom;
    if (scaled < 0) scaled = 0;
    if (scaled > 36) scaled = 36;
    return lut[(uint32_t)scaled];
}

/* ---- 512-byte sector-aligned stream staging ---- */

static uint32_t stage_begin(void) {
    if (st.sector_carry_len > 0u) {
        z_copy(g_stream_buf, g_sector_carry, st.sector_carry_len);
    }
    return st.sector_carry_len;
}

static void stage_finish(uint32_t total, uint32_t flush_all) {
    if (flush_all) {
        st.stream_len = total;
        st.sector_carry_len = 0u;
    } else {
        uint32_t aligned = total & ~(SECTOR_BYTES - 1u);
        uint32_t rem = total - aligned;
        if (rem > 0u) {
            z_copy(g_sector_carry, g_stream_buf + aligned, rem);
        }
        st.sector_carry_len = rem;
        st.stream_len = aligned;
    }
    st.stream_off = 0u;
}

static void finish_tick_or_ui(void);

static void dispatch_stream_or_next(uint32_t next_stage, uint32_t close_after) {
    st.want_close_after_write = close_after;
    st.next_after_write = next_stage;
    if (st.stream_len > 0u) {
        st.stage = ST_WRITE_STREAM;
    } else if (close_after) {
        st.want_close_after_write = 0u;
        st.stage = ST_CLOSE_FILE;
    } else if (next_stage == ST_WAIT) {
        finish_tick_or_ui();
    } else {
        st.stage = next_stage;
    }
}

/* ---- Stream packet builders ---- */

static void build_file_header_and_start_evt(void) {
    Z8tFileHeader hdr;
    z_zero(&hdr, (uint32_t)sizeof(hdr));
    hdr.magic[0] = Z8T_MAGIC_0; hdr.magic[1] = Z8T_MAGIC_1;
    hdr.magic[2] = Z8T_MAGIC_2; hdr.magic[3] = Z8T_MAGIC_3;
    hdr.magic[4] = Z8T_MAGIC_4; hdr.magic[5] = Z8T_MAGIC_5;
    hdr.magic[6] = Z8T_MAGIC_6; hdr.magic[7] = Z8T_MAGIC_7;
    hdr.version = (uint16_t)Z8T_VERSION;
    hdr.header_bytes = (uint16_t)sizeof(Z8tFileHeader);
    hdr.flags = (st.mode == MODE_AUTO ? Z8T_FLAG_AUTO_TRIGGER : 0u)
              | (fps_value() > 0u ? Z8T_FLAG_PREVIEW_ON : 0u);
    hdr.start_time_ms = st.sample_time_ms;
    hdr.start_pdaf_ms = (uint32_t)st.pdaf[3];
    hdr.sensor_w = 8256u;
    hdr.sensor_h = 5504u;
    hdr.preview_w = (uint16_t)PREV_W;
    hdr.preview_h = (uint16_t)PREV_H;
    hdr.preview_fmt = (uint8_t)(fps_value() > 0u ? Z8T_PREVIEW_FMT_YUV420P : Z8T_PREVIEW_FMT_NONE);
    hdr.target_telem_hz = 30u;
    hdr.target_preview_fps = (uint8_t)fps_value();
    hdr.focal_length_mm10 = st.focal_length;
    hdr.subject_mode = st.subject_setting;
    hdr.af_area_mode = st.af_area_setting;

    Z8tChunkHeader ch = {
        .type = (uint16_t)Z8T_CHUNK_EVENT,
        .flags = 0u,
        .payload_bytes = (uint32_t)sizeof(Z8tEventPayload)
    };
    Z8tEventPayload ev = {
        .time_ms = st.sample_time_ms,
        .pdaf_ms = (uint32_t)st.pdaf[3],
        .event_kind = Z8T_EVT_REC_START,
        .aux = (uint64_t)st.mode
    };

    uint32_t off = stage_begin();
    z_copy(g_stream_buf + off, &hdr, (uint32_t)sizeof(hdr)); off += (uint32_t)sizeof(hdr);
    z_copy(g_stream_buf + off, &ch, (uint32_t)sizeof(ch)); off += (uint32_t)sizeof(ch);
    z_copy(g_stream_buf + off, &ev, (uint32_t)sizeof(ev)); off += (uint32_t)sizeof(ev);
    stage_finish(off, 0u);
}

static void build_telem_chunk(void) {
    Z8tChunkHeader ch = {
        .type = (uint16_t)Z8T_CHUNK_TELEM,
        .flags = 0u,
        .payload_bytes = (uint32_t)sizeof(Z8tTelemPayload)
    };
    Z8tTelemPayload tp;
    z_zero(&tp, (uint32_t)sizeof(tp));
    tp.time_ms = st.sample_time_ms;
    tp.pdaf_ms = (uint32_t)st.pdaf[3];
    tp.ai_frame_id = ++st.seq_counter;
    tp.defocus_nm = st.pdaf[0];
    tp.lens_target = st.pdaf[1];
    uint8_t v3f = 1u;
    if (st.pdaf[4] == INT32_MAX || st.pdaf[4] == INT32_MIN) {
        tp.lens_pos = st.lens_pos_alt;
        v3f |= 2u;
    } else {
        tp.lens_pos = st.pdaf[4];
    }
    tp.pdaf_aux = st.pdaf[6];
    tp.af_status = st.pdaf[7];
    tp.focal_length = st.focal_length;
    tp.focus_dist_mm = st.dist_mm;
    tp.disp_mask = rd_u32(st.overlay + 0x000u);
    tp.af_mode = (uint16_t)rd_u32(st.overlay + 0x048u);
    tp.af_submode = (uint16_t)rd_u32(st.overlay + 0x04cu);
    tp.d_flags_78 = (uint16_t)rd_u32(st.overlay + 0x078u);
    tp.d_flags_98 = (uint16_t)rd_u32(st.overlay + 0x098u);
    tp.pt_x = rd_u16(st.overlay + 0x07cu);
    tp.pt_y = rd_u16(st.overlay + 0x07eu);
    tp.af_box_style = (uint8_t)rd_u32(st.overlay + 0x08cu);
    tp.af_box_state = (uint8_t)rd_u32(st.overlay + 0x090u);
    tp.subj_count = (uint8_t)rd_u32(st.overlay + 0x0e0u);
    tp.shutter_flag = st.shutter_flag;
    for (uint32_t i = 0u; i < 4u; ++i) {
        tp.af_rect[i] = rd_u16(st.overlay + 0x0a0u + i * 2u);
        tp.subj0[i] = rd_u16(st.overlay + 0x0acu + i * 2u);
        tp.subj1[i] = rd_u16(st.overlay + 0x0d0u + i * 2u);
    }
    tp.sensor_w = rd_u16(st.overlay + 0x0a8u);
    tp.sensor_h = rd_u16(st.overlay + 0x0aau);
    if (tp.sensor_w == 0u) tp.sensor_w = 8256u;
    if (tp.sensor_h == 0u) tp.sensor_h = 5504u;
    tp.subject_setting = st.subject_setting;
    tp.af_area_setting = st.af_area_setting;
    tp.rec_state = st.rec_state;
    tp.fnumber_x100 = st.fnumber_x100;
    tp.tv_apex_x192 = st.tv_apex_x192;
    tp.ev_comp_x6 = 0;
    tp.iso_value = 0u;
    tp.exp_mode = st.exp_mode;
    tp.release_mode = st.release_mode;
    tp.af_focus_mode = (uint8_t)st.af_focus_mode;
    tp.v3_flags = v3f;
    tp.lens_pos_alt = st.lens_pos_alt;

    uint32_t off = stage_begin();
    z_copy(g_stream_buf + off, &ch, (uint32_t)sizeof(ch)); off += (uint32_t)sizeof(ch);
    z_copy(g_stream_buf + off, &tp, (uint32_t)sizeof(tp)); off += (uint32_t)sizeof(tp);

    if (st.pending_evt_kind != 0u) {
        Z8tChunkHeader ech = {
            .type = (uint16_t)Z8T_CHUNK_EVENT,
            .flags = 0u,
            .payload_bytes = (uint32_t)sizeof(Z8tEventPayload)
        };
        Z8tEventPayload ev = {
            .time_ms = st.sample_time_ms,
            .pdaf_ms = (uint32_t)st.pdaf[3],
            .event_kind = st.pending_evt_kind,
            .aux = st.pending_evt_aux
        };
        z_copy(g_stream_buf + off, &ech, (uint32_t)sizeof(ech)); off += (uint32_t)sizeof(ech);
        z_copy(g_stream_buf + off, &ev, (uint32_t)sizeof(ev)); off += (uint32_t)sizeof(ev);
        st.pending_evt_kind = 0u;
        st.pending_evt_aux = 0u;
    }

    stage_finish(off, 0u);
}

static void build_event_chunk(uint32_t kind, uint64_t aux, uint32_t flush_all) {
    Z8tChunkHeader ch = {
        .type = (uint16_t)Z8T_CHUNK_EVENT,
        .flags = 0u,
        .payload_bytes = (uint32_t)sizeof(Z8tEventPayload)
    };
    Z8tEventPayload ev = {
        .time_ms = st.sample_time_ms,
        .pdaf_ms = (uint32_t)st.pdaf[3],
        .event_kind = kind,
        .aux = aux
    };
    uint32_t off = stage_begin();
    z_copy(g_stream_buf + off, &ch, (uint32_t)sizeof(ch)); off += (uint32_t)sizeof(ch);
    z_copy(g_stream_buf + off, &ev, (uint32_t)sizeof(ev)); off += (uint32_t)sizeof(ev);
    stage_finish(off, flush_all);
}

static void begin_frame_chunk(void) {
    Z8tChunkHeader ch = {
        .type = (uint16_t)Z8T_CHUNK_FRAME,
        .flags = (uint16_t)(st.frame_torn ? Z8T_FRAME_FLAG_TORN : 0u),
        .payload_bytes = (uint32_t)(sizeof(Z8tFrameHeader) + PREV_YUV_BYTES)
    };
    Z8tFrameHeader fh = {
        .time_ms = st.sample_time_ms,
        .pdaf_ms = (uint32_t)st.pdaf[3],
        .width = (uint16_t)PREV_W,
        .height = (uint16_t)PREV_H
    };
    uint32_t off = stage_begin();
    z_copy(g_stream_buf + off, &ch, (uint32_t)sizeof(ch)); off += (uint32_t)sizeof(ch);
    z_copy(g_stream_buf + off, &fh, (uint32_t)sizeof(fh)); off += (uint32_t)sizeof(fh);
    st.yuv_dst_off = off;
    st.yuv_row = 0u;
}
/* ---- UI text builders ---- */

static void build_status_text(char *out) {
    uint32_t p = 0u;
    out[0] = '\0';
    if (st.sd_failed) {
        p = str_append(out, p, FX_UI_TEXT, "SD ERR ");
        (void)u32_append(out, p, FX_UI_TEXT, st.err_code);
        return;
    }
    if (!st.recording) {
        if (st.mode == MODE_OFF) {
            (void)str_append(out, p, FX_UI_TEXT, "OFF");
        } else {
            p = str_append(out, p, FX_UI_TEXT, "ARMED #");
            (void)u32_append(out, p, FX_UI_TEXT, st.file_seq);
        }
        return;
    }
    p = str_append(out, p, FX_UI_TEXT, st.rec_state == Z8T_REC_STATE_TAIL ? "TAIL #" : "REC #");
    p = u32_append(out, p, FX_UI_TEXT, st.file_seq);
    p = str_append(out, p, FX_UI_TEXT, " ");
    p = u32_append(out, p, FX_UI_TEXT, st.telem_count);
    p = str_append(out, p, FX_UI_TEXT, "t/");
    p = u32_append(out, p, FX_UI_TEXT, st.frame_count);
    (void)str_append(out, p, FX_UI_TEXT, "f");
}

static void build_live_text(char *out) {
    uint32_t p = 0u;
    out[0] = '\0';
    if (st.pdaf[7] == 0) {
        p = str_append(out, p, FX_UI_TEXT, "AF:ON d=");
        p = i32_append(out, p, FX_UI_TEXT, st.pdaf[0] / 1000);
        p = str_append(out, p, FX_UI_TEXT, "um p=");
        (void)i32_append(out, p, FX_UI_TEXT, st.pdaf[4]);
    } else {
        p = str_append(out, p, FX_UI_TEXT, "AF:IDLE p=");
        (void)i32_append(out, p, FX_UI_TEXT, st.pdaf[4]);
    }
}

/* ---- SDK request helpers ---- */

static FxResult read_table_off(const FxServiceModule *api, uint32_t di, uint32_t off, uint32_t bytes) {
    return fx_sdk_platform(&st.client, api, FX_BIND_COPY, st.decl_leases[di],
                           (uint64_t)off, (uint64_t)bytes, 0, 0u);
}

static FxResult read_table(const FxServiceModule *api, uint32_t di, uint32_t bytes) {
    return read_table_off(api, di, 0u, bytes);
}

static FxResult call_u64(const FxServiceModule *api, uint64_t binding,
                         uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    uint64_t args[8] = {a0, a1, a2, a3, 0u, 0u, 0u, 0u};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, binding,
                           0u, 0u, args, (uint32_t)sizeof(args));
}

static FxResult mem_write_small(const FxServiceModule *api, uint32_t off, const void *src, uint32_t bytes) {
    uint8_t buf[sizeof(FxMemoryRequest) + 64u];
    if (!bytes || bytes > 64u) return FX_ARGUMENT;
    FxMemoryRequest req = {.handle = st.mem_handle, .bytes = bytes, .offset = st.buf_base_off + off};
    z_copy(buf, &req, (uint32_t)sizeof(req));
    z_copy(buf + sizeof(req), src, bytes);
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MEMORY],
                           FX_MEMORY_WRITE, 0u, buf, (uint32_t)sizeof(req) + bytes);
}

static FxResult mem_read_small(const FxServiceModule *api, uint32_t off, uint32_t bytes) {
    FxMemoryRequest req = {.handle = st.mem_handle, .bytes = bytes, .offset = st.buf_base_off + off};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MEMORY],
                           FX_MEMORY_READ, 0u, &req, (uint32_t)sizeof(req));
}

static FxResult machine_clean(const FxServiceModule *api, uint64_t addr, uint32_t bytes) {
    FxMachineRequest req = {.address = addr, .bytes = bytes};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MACHINE],
                           FX_MACHINE_CLEAN, 0u, &req, (uint32_t)sizeof(req));
}

static int ptr_valid(uint64_t p) {
    return p >= PTR_LO && p + PREV_PLANE <= PTR_HI;
}

static int should_capture_frame(void) {
    uint32_t iv = frame_interval_ms();
    if (iv == 0u || st.mem_handle == 0u || st.native_buf_addr == 0u) return 0;
    if (st.last_frame_ms == 0u) return 1;
    return st.sample_time_ms >= st.last_frame_ms && (st.sample_time_ms - st.last_frame_ms) >= (uint64_t)iv;
}

static void finish_tick_or_ui(void) {
    if (st.ui_dirty || (st.sample_time_ms >= st.last_ui_ms && (st.sample_time_ms - st.last_ui_ms) >= UI_REFRESH_MS)) {
        st.ui_dirty = 0u;
        st.ui_idx = 0u;
        st.last_ui_ms = st.sample_time_ms;
        st.stage = ST_UI_SYNC;
    } else {
        st.stage = ST_WAIT;
    }
}

static void begin_stop_recording(void) {
    if (st.file_open) {
        build_event_chunk(Z8T_EVT_REC_STOP, (uint64_t)st.telem_count, 1u);
        dispatch_stream_or_next(ST_CLOSE_FILE, 1u);
    } else {
        st.recording = 0u;
        st.rec_state = Z8T_REC_STATE_IDLE;
        st.af_debounce_cnt = 0u;
        st.ui_dirty = 1u;
        finish_tick_or_ui();
    }
}

static void decide_recording_action(void) {
    uint32_t af_active = (st.pdaf[7] == 0) ? 1u : 0u;
    uint32_t shutter_active = (st.shutter_flag != 0u) ? 1u : 0u;

    /* Track edge events */
    if (af_active != st.prev_af_active) {
        st.pending_evt_kind = af_active ? Z8T_EVT_AF_ON_START : Z8T_EVT_AF_ON_END;
        st.pending_evt_aux = (uint64_t)(uint32_t)st.pdaf[4];
        st.prev_af_active = af_active;
    } else if (shutter_active != st.prev_shutter) {
        st.pending_evt_kind = shutter_active ? Z8T_EVT_SHUTTER_ACTIVE : Z8T_EVT_SHUTTER_IDLE;
        st.pending_evt_aux = (uint64_t)(uint32_t)st.pdaf[4];
        st.prev_shutter = shutter_active;
    }

    if (st.mode == MODE_OFF || st.sd_failed) {
        if (st.recording) {
            begin_stop_recording();
            return;
        }
        finish_tick_or_ui();
        return;
    }

    if (st.mode == MODE_MANUAL) {
        st.rec_state = Z8T_REC_STATE_MANUAL;
        if (!st.file_open) {
            st.open_probes = 0u;
            st.stage = ST_OPEN_FILE;
            return;
        }
    } else {
        /* MODE_AUTO: debounce AF-ON (3 ticks ~100ms) or instant trigger on shutter */
        if (af_active || shutter_active) {
            if (!st.file_open) {
                if (shutter_active) {
                    st.af_debounce_cnt = AF_DEBOUNCE_TICKS;
                } else {
                    ++st.af_debounce_cnt;
                }
                if (st.af_debounce_cnt < AF_DEBOUNCE_TICKS) {
                    st.rec_state = Z8T_REC_STATE_IDLE;
                    finish_tick_or_ui();
                    return;
                }
                st.last_active_ms = st.sample_time_ms;
                st.rec_state = Z8T_REC_STATE_AF;
                st.open_probes = 0u;
                st.stage = ST_OPEN_FILE;
                return;
            }
            st.last_active_ms = st.sample_time_ms;
            st.rec_state = Z8T_REC_STATE_AF;
        } else if (st.recording) {
            st.af_debounce_cnt = 0u;
            uint64_t elapsed = st.sample_time_ms >= st.last_active_ms
                             ? (st.sample_time_ms - st.last_active_ms) : 0u;
            if (elapsed < tail_duration_ms()) {
                st.rec_state = Z8T_REC_STATE_TAIL;
            } else {
                begin_stop_recording();
                return;
            }
        } else {
            st.af_debounce_cnt = 0u;
            st.rec_state = Z8T_REC_STATE_IDLE;
            finish_tick_or_ui();
            return;
        }
    }

    /* Currently recording: write telemetry chunk (512B aligned), then optionally grab a preview frame */
    build_telem_chunk();
    ++st.telem_count;
    dispatch_stream_or_next(should_capture_frame() ? ST_READ_RGBDESC : ST_WAIT, 0u);
}

/* ---- Reply handler ---- */

static void handle_reply(const FxServiceModule *api, const FxServiceReply *r) {
    (void)api;
    switch (st.stage) {
    case ST_CONFIGURE:
        if (r->result != FX_OK) { st.stage = ST_FAULT; return; }
        st.idx = 0u;
        st.stage = ST_OPEN_BUILTIN;
        return;

    case ST_OPEN_BUILTIN:
        if (r->result != FX_OK) { st.stage = ST_FAULT; return; }
        st.builtins[st.idx] = r->value[0];
        if (++st.idx < BI_COUNT) return;
        st.idx = 0u;
        st.stage = ST_DECLARE;
        return;

    case ST_DECLARE:
        if (r->result != FX_OK && r->result != FX_BUSY) { st.stage = ST_FAULT; return; }
        if (++st.idx < DI_COUNT) return;
        st.idx = 0u;
        st.stage = ST_OPEN_DECL;
        return;

    case ST_OPEN_DECL:
        if (r->result != FX_OK) { st.stage = ST_FAULT; return; }
        st.decl_leases[st.idx] = r->value[0];
        if (++st.idx < DI_COUNT) return;
        st.stage = ST_ALLOC_MEM;
        return;

    case ST_ALLOC_MEM:
        if (r->result == FX_OK) {
            uint64_t raw = r->value[1];
            uint32_t align = (uint32_t)((64u - (raw & 63u)) & 63u);
            st.mem_handle = r->value[0];
            st.buf_base_off = align;
            st.native_buf_addr = raw + (uint64_t)align;
        } else {
            st.mem_handle = 0u;
            st.buf_base_off = 0u;
            st.native_buf_addr = 0u;
        }
        st.stage = ST_SCHED_INIT;
        return;

    case ST_SCHED_INIT:
        if (r->result == FX_OK) st.sched_ticket = r->value[0];
        st.mode = MODE_AUTO;
        st.fps_opt = FPS_OPT_5;
        st.tail_opt = TAIL_OPT_2S;
        st.file_seq = 1u;
        st.ui_idx = 0u;
        st.stage = ST_UI_SYNC;
        return;

    case ST_UI_SYNC:
        if (++st.ui_idx < UI_CTRL_COUNT) return;
        st.stage = ST_POLL_EVENTS;
        return;

    case ST_POLL_EVENTS:
        if (r->result == FX_OK && r->bytes == (uint32_t)sizeof(FxUiEvent)) {
            FxUiEvent ev;
            z_copy(&ev, r->data, (uint32_t)sizeof(ev));
            if (ev.event == FX_INPUT_CHANGE) {
                if (ev.control == UI_MODE && ev.value <= MODE_MANUAL) {
                    st.mode = ev.value;
                    st.sd_failed = 0u;
                    st.err_code = 0u;
                    st.ui_dirty = 1u;
                } else if (ev.control == UI_FPS && ev.value <= FPS_OPT_OFF) {
                    st.fps_opt = ev.value;
                    st.ui_dirty = 1u;
                } else if (ev.control == UI_TAIL && ev.value <= TAIL_OPT_5S) {
                    st.tail_opt = ev.value;
                    st.ui_dirty = 1u;
                }
            }
            /* Drain all queued events before sampling */
            return;
        }
        st.stage = ST_READ_PDAF;
        return;

    case ST_READ_PDAF:
        if (r->result == FX_OK && r->bytes >= 32u) {
            for (uint32_t i = 0u; i < 8u; ++i) st.pdaf[i] = rd_i32(r->data + i * 4u);
        }
        st.stage = ST_READ_CAP;
        return;

    case ST_READ_CAP:
        if (r->result == FX_OK && r->bytes >= 2u) {
            st.shutter_flag = r->data[1];
        }
        /* Fast path when OFF and not recording: skip remaining reads */
        if (st.mode == MODE_OFF && !st.recording) {
            finish_tick_or_ui();
            return;
        }
        /* Fast path when ARMED idle in AUTO mode and neither AF nor shutter is active */
        if (st.mode == MODE_AUTO && !st.recording && st.pdaf[7] != 0 && st.shutter_flag == 0u) {
            st.prev_af_active = 0u;
            st.prev_shutter = 0u;
            st.af_debounce_cnt = 0u;
            finish_tick_or_ui();
            return;
        }
        st.stage = ST_READ_OVERLAY;
        return;

    case ST_READ_OVERLAY:
        if (r->result == FX_OK && r->bytes >= 256u) {
            z_copy(st.overlay, r->data, 256u);
        }
        st.stage = ST_READ_DIST;
        return;

    case ST_READ_DIST:
        if (r->result == FX_OK && r->bytes >= 4u) st.dist_mm = rd_u32(r->data);
        st.stage = ST_READ_POS;
        return;

    case ST_READ_POS:
        if (r->result == FX_OK && r->bytes >= 8u) {
            st.focal_length = rd_u32(r->data);
            st.lens_pos_alt = rd_i32(r->data + 4u);
        }
        st.stage = ST_READ_SUBJ;
        return;

    case ST_READ_SUBJ:
        if (r->result == FX_OK && r->bytes >= 4u) st.subject_setting = rd_u32(r->data);
        st.stage = ST_READ_AREA;
        return;

    case ST_READ_AREA:
        if (r->result == FX_OK && r->bytes >= 8u) {
            st.af_focus_mode = rd_u32(r->data);
            st.af_area_setting = rd_u32(r->data + 4u);
        }
        st.stage = ST_READ_EXP;
        return;

    case ST_READ_EXP:
        if (r->result == FX_OK && r->bytes >= EXP_BLOCK_BYTES) {
            st.exp_mode = (uint8_t)rd_u32(r->data + 0x00u);
            uint32_t av_den = rd_u32(r->data + 0x08u);
            int32_t  av_num = rd_i32(r->data + 0x0Cu);
            st.fnumber_x100 = apex_av_to_fnum_x100(av_den, av_num);
            uint32_t tv_den = rd_u32(r->data + 0x24u);
            int32_t  tv_num = rd_i32(r->data + 0x28u);
            if (tv_den > 0u) {
                int64_t tv192 = ((int64_t)tv_num * 192) / (int64_t)tv_den;
                if (tv192 < -32768) tv192 = -32768;
                if (tv192 > 32767) tv192 = 32767;
                st.tv_apex_x192 = (int16_t)tv192;
            } else {
                st.tv_apex_x192 = 0;
            }
            st.release_mode = (uint8_t)rd_u32(r->data + 0xB8u);
        }
        decide_recording_action();
        return;
    case ST_OPEN_FILE:
        if (r->result != FX_OK) {
            st.sd_failed = 1u;
            st.err_code = r->result;
            st.ui_dirty = 1u;
            finish_tick_or_ui();
            return;
        }
        st.stage = ST_OPEN_CLEAN_PATH;
        return;

    case ST_OPEN_CLEAN_PATH:
        if (r->result != FX_OK) {
            st.sd_failed = 1u;
            st.err_code = r->result;
            st.ui_dirty = 1u;
            finish_tick_or_ui();
            return;
        }
        st.stage = ST_OPEN_PROBE;
        return;

    case ST_OPEN_PROBE:
        if (r->result == FX_OK) {
            int32_t fd = (int32_t)(uint32_t)r->value[0];
            if (fd >= 0) {
                /* File already exists: close probe handle and try next index */
                st.probe_fd = fd;
                st.stage = ST_OPEN_PROBE_CLOSE;
                return;
            }
        }
        st.stage = ST_OPEN_CREATE;
        return;

    case ST_OPEN_PROBE_CLOSE:
        st.probe_fd = -1;
        if (++st.open_probes < MAX_OPEN_PROBES) {
            st.file_seq = (st.file_seq % 9999u) + 1u;
            st.stage = ST_OPEN_FILE;
            return;
        }
        st.sd_failed = 1u;
        st.err_code = 0xE003u;
        st.ui_dirty = 1u;
        finish_tick_or_ui();
        return;

    case ST_OPEN_CREATE: {
        int32_t fd = (r->result == FX_OK) ? (int32_t)(uint32_t)r->value[0] : -1;
        if (r->result == FX_OK && fd >= 0) {
            st.file_open = 1u;
            st.card_fd = fd;
            st.recording = 1u;
            st.telem_count = 0u;
            st.frame_count = 0u;
            st.torn_count = 0u;
            st.last_frame_ms = 0u;
            st.sector_carry_len = 0u;
            st.ui_dirty = 1u;
            build_file_header_and_start_evt();
            dispatch_stream_or_next(ST_WAIT, 0u);
            return;
        }
        st.sd_failed = 1u;
        st.err_code = (r->result != FX_OK) ? r->result : (uint32_t)fd;
        st.ui_dirty = 1u;
        finish_tick_or_ui();
        return;
    }

    case ST_WRITE_STREAM:
        if (r->result != FX_OK) {
            st.sd_failed = 1u;
            st.err_code = r->result;
            st.ui_dirty = 1u;
            st.stage = st.file_open ? ST_CLOSE_FILE : ST_WAIT;
            return;
        }
        st.stage = ST_WRITE_ZERO_DONE;
        return;

    case ST_WRITE_ZERO_DONE:
        if (r->result != FX_OK) {
            st.sd_failed = 1u;
            st.err_code = r->result;
            st.ui_dirty = 1u;
            st.stage = st.file_open ? ST_CLOSE_FILE : ST_WAIT;
            return;
        }
        st.stage = ST_WRITE_CLEAN;
        return;

    case ST_WRITE_CLEAN:
        if (r->result != FX_OK) {
            st.sd_failed = 1u;
            st.err_code = r->result;
            st.ui_dirty = 1u;
            st.stage = st.file_open ? ST_CLOSE_FILE : ST_WAIT;
            return;
        }
        st.card_wr = UINT32_MAX;
        st.stage = ST_WRITE_CARD;
        return;

    case ST_WRITE_CARD:
        st.card_wr = (r->result == FX_OK) ? (uint32_t)r->value[0] : UINT32_MAX;
        st.stage = ST_WRITE_READ_DONE;
        return;

    case ST_WRITE_READ_DONE: {
        uint32_t done = (r->result == FX_OK && r->bytes >= 4u) ? rd_u32(r->data) : 0u;
        if (st.card_wr != 0u || done != st.stream_len) {
            st.sd_failed = 1u;
            st.err_code = st.card_wr ? st.card_wr : 0xE001u;
            st.ui_dirty = 1u;
            st.stage = st.file_open ? ST_CLOSE_FILE : ST_WAIT;
            return;
        }
        if (st.want_close_after_write) {
            st.want_close_after_write = 0u;
            st.stage = ST_CLOSE_FILE;
            return;
        }
        if (st.next_after_write == ST_WAIT) {
            finish_tick_or_ui();
        } else {
            st.stage = st.next_after_write;
        }
        return;
    }

    case ST_READ_RGBDESC: {
        if (r->result != FX_OK || r->bytes < 8u) {
            finish_tick_or_ui();
            return;
        }
        uint32_t count = rd_u32(r->data);
        uint32_t next_wr = rd_u32(r->data + 4u);
        if (count == 0u || count > RING_SLOTS || next_wr >= RING_SLOTS) {
            finish_tick_or_ui();
            return;
        }
        uint32_t slot = (next_wr + 4u) % RING_SLOTS;
        st.cap_slot_off = slot * RING_STRIDE;
        st.stage = ST_RGB_FID_PRE;
        return;
    }

    case ST_RGB_FID_PRE:
        if (r->result != FX_OK || r->bytes < 4u) {
            finish_tick_or_ui();
            return;
        }
        st.cap_frame_id = rd_u32(r->data);
        st.stage = ST_RGB_DESC;
        return;

    case ST_RGB_DESC: {
        if (r->result != FX_OK || r->bytes < RING_DESC_BYTES) {
            finish_tick_or_ui();
            return;
        }
        uint16_t w0 = rd_u16(r->data + 0x28u);
        uint16_t w1 = rd_u16(r->data + 0x36u);
        uint16_t h  = rd_u16(r->data + 0x38u);
        uint64_t p0 = rd_u64(r->data + 0x50u);
        uint64_t p1 = rd_u64(r->data + 0x58u);
        uint64_t p2 = rd_u64(r->data + 0x60u);
        if (w0 != PREV_W || w1 != PREV_W || h != PREV_H ||
            !ptr_valid(p0) || !ptr_valid(p1) || !ptr_valid(p2)) {
            finish_tick_or_ui();
            return;
        }
        st.rgb_ptrs[0] = p0;
        st.rgb_ptrs[1] = p1;
        st.rgb_ptrs[2] = p2;
        st.cap_contiguous = (p1 == p0 + PREV_PLANE && p2 == p0 + 2u * PREV_PLANE) ? 1u : 0u;
        st.plane_idx = 0u;
        st.frame_torn = 0u;
        st.stage = ST_RGB_INVAL;
        return;
    }

    case ST_RGB_INVAL:
        if (r->result != FX_OK) {
            finish_tick_or_ui();
            return;
        }
        st.stage = ST_COPY_PLANE;
        return;

    case ST_COPY_PLANE:
        if (r->result != FX_OK) {
            finish_tick_or_ui();
            return;
        }
        if (!st.cap_contiguous && ++st.plane_idx < 3u) {
            st.stage = ST_RGB_INVAL;
            return;
        }
        st.stage = ST_RECHECK_RGBDESC;
        return;

    case ST_RECHECK_RGBDESC:
        if (r->result == FX_OK && r->bytes >= 4u) {
            uint32_t after_fid = rd_u32(r->data);
            if (after_fid != st.cap_frame_id) {
                st.frame_torn = 1u;
                ++st.torn_count;
            }
        }
        st.stage = ST_PULL_RGB;
        return;

    case ST_PULL_RGB:
        if (r->result != FX_OK) {
            finish_tick_or_ui();
            return;
        }
        begin_frame_chunk();
        st.stage = ST_CONVERT_YUV;
        return;

    case ST_CONVERT_YUV:
        if (r->result == FX_OK) st.sched_ticket = r->value[0];
        if (st.mode == MODE_OFF && st.file_open) {
            st.stage = ST_CLOSE_FILE;
            return;
        }
        if (st.yuv_row >= PREV_H) {
            stage_finish(st.yuv_dst_off + PREV_YUV_BYTES, 0u);
            ++st.frame_count;
            st.last_frame_ms = st.sample_time_ms;
            dispatch_stream_or_next(ST_WAIT, 0u);
        }
        return;

    case ST_CLOSE_FILE:
        st.file_open = 0u;
        st.card_fd = -1;
        st.recording = 0u;
        st.rec_state = Z8T_REC_STATE_IDLE;
        st.sector_carry_len = 0u;
        st.af_debounce_cnt = 0u;
        st.file_seq = (st.file_seq % 9999u) + 1u;
        st.ui_dirty = 1u;
        finish_tick_or_ui();
        return;

    case ST_WAIT:
        if (r->result == FX_OK) st.sched_ticket = r->value[0];
        st.stage = ST_POLL_EVENTS;
        return;

    default:
        return;
    }
}

/* ---- Request issuer ---- */

static FxResult issue_request(const FxServiceModule *api) {
    switch (st.stage) {
    case ST_CONFIGURE:
        return fx_sdk_lifecycle(&st.client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);

    case ST_OPEN_BUILTIN:
        return fx_sdk_open(&st.client, api, builtin_names[st.idx], 1u);

    case ST_DECLARE:
        return fx_sdk_declare(&st.client, api, &decls[st.idx]);

    case ST_OPEN_DECL:
        return fx_sdk_open(&st.client, api, decls[st.idx].name, 1u);

    case ST_ALLOC_MEM:
        return fx_sdk_memory_allocate(&st.client, api, st.builtins[BI_MEMORY], NATIVE_BUF_BYTES, 1u);

    case ST_SCHED_INIT:
        return fx_sdk_wait(&st.client, api, st.builtins[BI_SCHEDULE], 0u, 0u);

    case ST_UI_SYNC: {
        FxUiControl c;
        z_zero(&c, (uint32_t)sizeof(c));
        c.abi = 1u;
        c.bytes = (uint32_t)sizeof(c);
        c.id = UI_PAGE + st.ui_idx;
        c.parent = (st.ui_idx == 0u) ? 0u : UI_PAGE;
        c.flags = FX_UI_VISIBLE;

        if (c.id == UI_PAGE) {
            c.kind = FX_UI_PAGE;
            c.flags |= FX_UI_ENABLED;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "AF Recorder");
        } else if (c.id == UI_MODE) {
            c.kind = FX_UI_CHOICE;
            c.flags |= FX_UI_ENABLED;
            c.value = st.mode;
            c.option_count = 3u;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "Record Mode");
            (void)str_append(c.options[0], 0u, FX_UI_TEXT, "OFF");
            (void)str_append(c.options[1], 0u, FX_UI_TEXT, "AUTO (AF-ON)");
            (void)str_append(c.options[2], 0u, FX_UI_TEXT, "MANUAL");
        } else if (c.id == UI_FPS) {
            c.kind = FX_UI_CHOICE;
            c.flags |= FX_UI_ENABLED;
            c.value = st.fps_opt;
            c.option_count = 4u;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "Preview FPS");
            (void)str_append(c.options[0], 0u, FX_UI_TEXT, "5 fps");
            (void)str_append(c.options[1], 0u, FX_UI_TEXT, "10 fps");
            (void)str_append(c.options[2], 0u, FX_UI_TEXT, "2 fps");
            (void)str_append(c.options[3], 0u, FX_UI_TEXT, "OFF (Telem)");
        } else if (c.id == UI_TAIL) {
            c.kind = FX_UI_CHOICE;
            c.flags |= FX_UI_ENABLED;
            c.value = st.tail_opt;
            c.option_count = 4u;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "Post Tail");
            (void)str_append(c.options[0], 0u, FX_UI_TEXT, "2.0s");
            (void)str_append(c.options[1], 0u, FX_UI_TEXT, "1.0s");
            (void)str_append(c.options[2], 0u, FX_UI_TEXT, "3.0s");
            (void)str_append(c.options[3], 0u, FX_UI_TEXT, "5.0s");
        } else if (c.id == UI_STATUS) {
            c.kind = FX_UI_ACTION;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "Status");
            build_status_text(c.text);
        } else {
            c.kind = FX_UI_ACTION;
            (void)str_append(c.label, 0u, FX_UI_TEXT, "Live AF");
            build_live_text(c.text);
        }
        return fx_sdk_ui(&st.client, api, &c);
    }

    case ST_POLL_EVENTS:
        return fx_sdk_events(&st.client, api);

    case ST_READ_PDAF:
        st.sample_time_ms = api->time_ms;
        return read_table(api, DI_PDAF, 32u);

    case ST_READ_CAP:
        return read_table(api, DI_CAP, 8u);

    case ST_READ_OVERLAY:
        return read_table(api, DI_OVERLAY, 256u);

    case ST_READ_DIST:
        return read_table(api, DI_DIST, 8u);

    case ST_READ_POS:
        return read_table(api, DI_POS, 8u);

    case ST_READ_SUBJ:
        return read_table(api, DI_SUBJ, 4u);

    case ST_READ_AREA:
        return read_table(api, DI_AREA, 8u);

    case ST_READ_EXP:
        return read_table(api, DI_EXP, EXP_BLOCK_BYTES);
    case ST_OPEN_FILE: {
        if (st.mem_handle == 0u || st.native_buf_addr == 0u) {
            st.sd_failed = 1u;
            st.err_code = 0xE002u;
            st.ui_dirty = 1u;
            finish_tick_or_ui();
            return FX_OK;
        }
        char path[40];
        uint32_t p = 0u;
        p = str_append(path, p, (uint32_t)sizeof(path), "B:\\FENESTRA\\");
        format_filename(path + p, (uint32_t)sizeof(path) - p, st.file_seq);
        uint32_t len = 0u;
        while (len < sizeof(path) && path[len]) ++len;
        return mem_write_small(api, OFF_PATH, path, len + 1u);
    }

    case ST_OPEN_CLEAN_PATH:
        return machine_clean(api, st.native_buf_addr + OFF_PATH, 64u);

    case ST_OPEN_PROBE:
        return call_u64(api, st.builtins[BI_CARD_OPEN], st.native_buf_addr + OFF_PATH, 0u, 0u, 0u);

    case ST_OPEN_PROBE_CLOSE:
        return call_u64(api, st.builtins[BI_CARD_CLOSE], (uint64_t)(uint32_t)st.probe_fd, 0u, 0u, 0u);

    case ST_OPEN_CREATE:
        return call_u64(api, st.builtins[BI_CARD_OPEN], st.native_buf_addr + OFF_PATH, 0x101u, 0u, 0u);

    case ST_WRITE_STREAM:
        return fx_sdk_memory_module(&st.client, api, st.builtins[BI_MEMORY],
                                    st.mem_handle, st.buf_base_off + OFF_DATA,
                                    g_stream_buf, st.stream_len, 0u);

    case ST_WRITE_ZERO_DONE: {
        uint8_t zero[4] = {0u, 0u, 0u, 0u};
        return mem_write_small(api, OFF_DONE, zero, 4u);
    }

    case ST_WRITE_CLEAN: {
        uint32_t clean_bytes = (0x40u + st.stream_len + 63u) & ~63u;
        return machine_clean(api, st.native_buf_addr + OFF_DONE, clean_bytes);
    }

    case ST_WRITE_CARD:
        return call_u64(api, st.builtins[BI_CARD_WRITE], (uint64_t)(uint32_t)st.card_fd,
                        st.native_buf_addr + OFF_DATA, (uint64_t)st.stream_len,
                        st.native_buf_addr + OFF_DONE);

    case ST_WRITE_READ_DONE:
        return mem_read_small(api, OFF_DONE, 4u);

    case ST_READ_RGBDESC:
        return read_table_off(api, DI_RGBRING, 0u, 8u);

    case ST_RGB_FID_PRE:
        return read_table_off(api, DI_RGBRING, st.cap_slot_off + 0x08u, 4u);

    case ST_RGB_DESC:
        return read_table_off(api, DI_RGBRING, st.cap_slot_off + RING_DESC_OFF, RING_DESC_BYTES);

    case ST_RGB_INVAL: {
        uint64_t ptr = st.cap_contiguous ? st.rgb_ptrs[0] : st.rgb_ptrs[st.plane_idx];
        uint32_t len = st.cap_contiguous ? PREV_RGB_BYTES : PREV_PLANE;
        return call_u64(api, st.decl_leases[DI_INVAL], ptr, (uint64_t)len, 0u, 0u);
    }

    case ST_COPY_PLANE: {
        uint64_t dst = st.native_buf_addr + OFF_DATA +
                       (st.cap_contiguous ? 0u : (uint64_t)st.plane_idx * (uint64_t)PREV_PLANE);
        uint64_t src = st.cap_contiguous ? st.rgb_ptrs[0] : st.rgb_ptrs[st.plane_idx];
        uint32_t len = st.cap_contiguous ? PREV_RGB_BYTES : PREV_PLANE;
        return call_u64(api, st.decl_leases[DI_MEMCPY], dst, src, (uint64_t)len, 0u);
    }

    case ST_RECHECK_RGBDESC:
        return read_table_off(api, DI_RGBRING, st.cap_slot_off + 0x08u, 4u);

    case ST_PULL_RGB:
        return fx_sdk_memory_module(&st.client, api, st.builtins[BI_MEMORY],
                                    st.mem_handle, st.buf_base_off + OFF_DATA,
                                    g_rgb_buf, PREV_RGB_BYTES, 1u);

    case ST_CONVERT_YUV:
        if (st.yuv_row < PREV_H) {
            rgb888p_to_yuv420p_slice(g_stream_buf + st.yuv_dst_off, st.yuv_row, YUV_SLICE_ROWS);
            st.yuv_row += YUV_SLICE_ROWS;
        }
        return fx_sdk_wait(&st.client, api, st.builtins[BI_SCHEDULE], st.sched_ticket, 1u);

    case ST_CLOSE_FILE:
        return call_u64(api, st.builtins[BI_CARD_CLOSE], (uint64_t)(uint32_t)st.card_fd, 0u, 0u, 0u);

    case ST_WAIT: {
        /* ~33 ms (30 Hz) when recording or armed; ~200 ms when OFF */
        uint32_t wait_ticks = (st.mode == MODE_OFF && !st.recording) ? 200u : 33u;
        return fx_sdk_wait(&st.client, api, st.builtins[BI_SCHEDULE], st.sched_ticket, wait_ticks);
    }

    default:
        return FX_OK;
    }
}

int fenestra_module_entry(const FxServiceModule *api) {
    if (!api || api->service_abi != FX_SERVICE_ABI) return 1;

    if (api->event == FX_EVENT_STOP && st.file_open && st.stage != ST_CLOSE_FILE) {
        st.mode = MODE_OFF;
        st.want_close_after_write = 0u;
        if (!st.client.pending) st.stage = ST_CLOSE_FILE;
    }

    if (st.client.pending) {
        FxServiceReply reply;
        FxResult taken = fx_sdk_take(&st.client, api, &reply);
        if (taken == FX_BUSY) return 0;
        if (taken != FX_OK) {
            st.stage = ST_FAULT;
            return 0;
        }
        handle_reply(api, &reply);
    }

    if (st.stage == ST_FAULT) return 0;

    FxResult issued = issue_request(api);
    if (issued != FX_OK && issued != FX_BUSY) {
        st.stage = ST_FAULT;
    }
    return 0;
}