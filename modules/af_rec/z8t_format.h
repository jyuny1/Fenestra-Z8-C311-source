/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef Z8T_FORMAT_H
#define Z8T_FORMAT_H

#include <stdint.h>

#define Z8T_MAGIC_0 'Z'
#define Z8T_MAGIC_1 '8'
#define Z8T_MAGIC_2 'A'
#define Z8T_MAGIC_3 'F'
#define Z8T_MAGIC_4 'R'
#define Z8T_MAGIC_5 'E'
#define Z8T_MAGIC_6 'C'
#define Z8T_MAGIC_7 '1'

enum {
    Z8T_VERSION = 1u,
    Z8T_PREVIEW_FMT_NONE = 0u,
    Z8T_PREVIEW_FMT_YUV420P = 1u,
    Z8T_PREVIEW_FMT_RGB888P = 2u,
    Z8T_PREVIEW_FMT_RGB565 = 3u
};

enum {
    Z8T_CHUNK_TELEM = 1u,
    Z8T_CHUNK_FRAME = 2u,
    Z8T_CHUNK_EVENT = 3u
};

enum {
    Z8T_FLAG_AUTO_TRIGGER = 1u << 0,
    Z8T_FLAG_PREVIEW_ON   = 1u << 1
};

enum {
    Z8T_FRAME_FLAG_TORN = 1u << 0
};

enum {
    Z8T_EVT_REC_START       = 1u,
    Z8T_EVT_REC_STOP        = 2u,
    Z8T_EVT_AF_ON_START     = 3u,
    Z8T_EVT_AF_ON_END       = 4u,
    Z8T_EVT_SHUTTER_ACTIVE  = 5u,
    Z8T_EVT_SHUTTER_IDLE    = 6u,
    Z8T_EVT_FRAME_TORN      = 7u,
    Z8T_EVT_WRITE_ERR       = 8u
};

enum {
    Z8T_REC_STATE_IDLE   = 0u,
    Z8T_REC_STATE_AF     = 1u,
    Z8T_REC_STATE_TAIL   = 2u,
    Z8T_REC_STATE_MANUAL = 3u
};

typedef struct __attribute__((packed)) {
    uint8_t  magic[8];
    uint16_t version;
    uint16_t header_bytes;
    uint32_t flags;
    uint64_t start_time_ms;
    uint32_t start_pdaf_ms;
    uint16_t sensor_w;
    uint16_t sensor_h;
    uint16_t preview_w;
    uint16_t preview_h;
    uint8_t  preview_fmt;
    uint8_t  target_telem_hz;
    uint8_t  target_preview_fps;
    uint8_t  reserved0;
    uint32_t focal_length_mm10;
    uint32_t subject_mode;
    uint32_t af_area_mode;
    uint8_t  reserved[12];
} Z8tFileHeader;

typedef struct __attribute__((packed)) {
    uint16_t type;
    uint16_t flags;
    uint32_t payload_bytes;
} Z8tChunkHeader;

typedef struct __attribute__((packed)) {
    uint64_t time_ms;
    uint32_t pdaf_ms;
    uint32_t ai_frame_id;
    int32_t  defocus_nm;
    int32_t  lens_target;
    int32_t  lens_pos;
    int32_t  pdaf_aux;
    int32_t  af_status;
    uint32_t focal_length;
    uint32_t focus_dist_mm;
    uint32_t disp_mask;
    uint16_t af_mode;
    uint16_t af_submode;
    uint16_t d_flags_78;
    uint16_t d_flags_98;
    uint16_t pt_x;
    uint16_t pt_y;
    uint8_t  af_box_style;
    uint8_t  af_box_state;
    uint8_t  subj_count;
    uint8_t  shutter_flag;
    uint16_t af_rect[4];
    uint16_t subj0[4];
    uint16_t subj1[4];
    uint16_t sensor_w;
    uint16_t sensor_h;
    uint32_t subject_setting;
    uint32_t af_area_setting;
    uint32_t rec_state;
    /* v3 exposure & camera-state fields (24 bytes; all 0 in v1/v2) */
    uint16_t fnumber_x100;     /* live F-number * 100 (e.g. 560 = f/5.6), 0=unknown */
    int16_t  tv_apex_x192;     /* shutter APEX Tv * 192 (e.g. 1344 = 1/125s), 0=unknown */
    int16_t  ev_comp_x6;       /* EV bias in 1/6 EV steps, 0=unknown */
    uint16_t iso_value;        /* ISO value, 0=unknown */
    uint8_t  exp_mode;         /* raw DSID 0x0A03D7C6EC exposure mode */
    uint8_t  release_mode;     /* raw DSID 0x2126 (0=S,1=CL,2=CH,3=C30,4=C120,5=C60,6=C15) */
    uint8_t  af_focus_mode;    /* raw DSID 0x0A03D7C8B4 focus mode */
    uint8_t  v3_flags;         /* bit0=has_exposure_v3, bit1=lens_pos_from_alt */
    int32_t  lens_pos_alt;     /* ADDR_POS+4 secondary lens position */
    uint32_t reserved_v3[2];
} Z8tTelemPayload;

typedef struct __attribute__((packed)) {
    uint64_t time_ms;
    uint32_t pdaf_ms;
    uint16_t width;
    uint16_t height;
} Z8tFrameHeader;

typedef struct __attribute__((packed)) {
    uint64_t time_ms;
    uint32_t pdaf_ms;
    uint32_t event_kind;
    uint64_t aux;
} Z8tEventPayload;

_Static_assert(sizeof(Z8tFileHeader) == 64u, "Z8tFileHeader must be 64 bytes");
_Static_assert(sizeof(Z8tChunkHeader) == 8u, "Z8tChunkHeader must be 8 bytes");
_Static_assert(sizeof(Z8tTelemPayload) == 128u, "Z8tTelemPayload must be 128 bytes");
_Static_assert(sizeof(Z8tFrameHeader) == 16u, "Z8tFrameHeader must be 16 bytes");
_Static_assert(sizeof(Z8tEventPayload) == 24u, "Z8tEventPayload must be 24 bytes");

#endif /* Z8T_FORMAT_H */