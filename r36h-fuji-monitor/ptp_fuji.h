#ifndef PTP_FUJI_H
#define PTP_FUJI_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FUJI_VID              0x04cb
#define FUJI_LV_HANDLE        0x80000001u
#define FUJI_MAX_PROP_VALUES  256
#define FUJI_MAX_LV_ENUM      16
#define FUJI_MAX_STR_LEN      24
#define FUJI_MAX_OPS          64

enum {
    PROP_APERTURE = 0,
    PROP_SHUTTER  = 1,
    PROP_ISO      = 2,
    PROP_WB       = 3,
    PROP_COUNT    = 4
};

/* Extended WB properties exposed in WB sub-menu */
enum {
    WB_EXTRA_KELVIN  = 0,  /* 0xD26F / 0xD017 : full 2500..10000K, step 100K */
    WB_EXTRA_SHIFT_R = 1,  /* 0xD26D / 0xD00B : INT16 -9..+9 */
    WB_EXTRA_SHIFT_B = 2,  /* 0xD26E / 0xD00C : INT16 -9..+9 */
    WB_EXTRA_COUNT   = 3
};

/* Unified slot IDs passed to fuji_step_prop / fuji_poll_one_prop */
enum {
    SLOT_APERTURE   = 0,
    SLOT_SHUTTER    = 1,
    SLOT_ISO        = 2,
    SLOT_WB         = 3,
    SLOT_WB_KELVIN  = 4,
    SLOT_WB_SHIFT_R = 5,
    SLOT_WB_SHIFT_B = 6,
    SLOT_TOTAL      = 7
};

#define FUJI_WB_MODE_KELVIN 0x8007u

typedef struct {
    const char *label;      /* "F", "SS", "ISO", "WB", "K", "R", "B" */
    const char *long_label; /* "APERTURE", "SHUTTER", "ISO", "WB", "KELVIN", "SHIFT R", "SHIFT B" */
    uint16_t prop_code;
    uint16_t data_type;     /* PTP DTC: 0x0001..0x0006, 0xFFFF=STR */
    uint8_t  get_set;       /* 0=RO, 1=RW */
    bool     available;
    bool     is_string;
    bool     is_range;      /* true when PTP form==1 (RangeForm) */
    int32_t  range_min;
    int32_t  range_max;
    int32_t  range_step;
    uint32_t current_val;
    char     current_str[FUJI_MAX_STR_LEN];
    int      current_idx;   /* -1 if not found in enum */
    int      num_values;
    uint32_t values[FUJI_MAX_PROP_VALUES];
    char     str_values[FUJI_MAX_PROP_VALUES][FUJI_MAX_STR_LEN];
    char     display[32];
} fuji_prop_t;

typedef struct {
    /* Runtime libusb handle */
    void    *libusb_so;
    void    *usb_ctx;
    void    *usb_handle;
    int      intf_num;
    uint8_t  ep_in;
    uint8_t  ep_out;
    uint16_t usb_pid;

    /* Session & capabilities */
    bool     connected;
    bool     liveview_open;
    bool     lv_fast_mode;  /* true: 0x1009+0x100B only; false: 0x1008+0x1009+0x100B */
    bool     recording;
    uint32_t tx_id;
    int      num_ops;
    uint16_t ops[FUJI_MAX_OPS];
    char     vendor_desc[64];

    /* Camera properties: Aperture, Shutter, ISO, WB */
    fuji_prop_t props[PROP_COUNT];

    /* Extended WB properties: Kelvin, Shift R, Shift B */
    fuji_prop_t wb_props[WB_EXTRA_COUNT];

    /* Live View size/quality state & camera-supported enum values */
    uint32_t lv_size_val;
    uint16_t lv_size_dtc;
    bool     lv_size_writable;
    int      lv_size_enum_cnt;
    uint32_t lv_size_enum[FUJI_MAX_LV_ENUM];

    uint32_t lv_qual_val;
    uint16_t lv_qual_dtc;
    bool     lv_qual_writable;
    bool     lv_qual_locked; /* true after camera rejects all alt LV_QUAL values with 0xA002 */
    int      lv_qual_enum_cnt;
    uint32_t lv_qual_enum[FUJI_MAX_LV_ENUM];

    /* Camera battery state (via 0x5001 BatteryLevel, fallback 0xD36B STR) */
    int      cam_bat_pct;       /* 0..100, or -1 if unavailable */
    uint16_t cam_bat_prop;      /* 0x5001 or 0xD36B */
    uint16_t cam_bat_dtc;       /* 0xFFFF for STR */
    int      cam_bat_max;       /* e.g. 3..10 if bar scale, 100 if percent */

    /* Camera-body REC sync state (via Fujifilm 0xD284 elapsed & 0xD285 remaining) */
    bool     rec_have_el;
    bool     rec_have_rem;
    int      rec_prev_el;
    int      rec_prev_rem;
    bool     rec_props_seen;
    uint32_t rec_last_tick_ms;
    uint32_t rec_last_cmd_ms;
    int      rec_diag_logs;

    /* Reusable bulk RX buffer */
    uint8_t *rx_buf;
    size_t   rx_cap;
    size_t   rx_len;

    /* Diagnostics */
    char     last_error[160];
    uint32_t rec_start_ms;
    int      lv_empty_streak;
} fuji_cam_t;

int  fuji_init(fuji_cam_t *cam);
void fuji_shutdown(fuji_cam_t *cam);

void fuji_log_open(const char *path);
void fuji_log(const char *fmt, ...);
void fuji_log_close(void);

int  fuji_connect(fuji_cam_t *cam);
void fuji_disconnect(fuji_cam_t *cam);

/* Returns 0 on frame ready, 1 on empty/busy/not-ready, <0 on USB/fatal error. */
int  fuji_fetch_liveview(fuji_cam_t *cam, const uint8_t **jpeg_ptr, size_t *jpeg_len);

/* Full descriptor query (0x1014) for all 4 main + 3 extended WB slots. */
int  fuji_query_props(fuji_cam_t *cam);

/* Ultra-fast value-only poll (0x1015) for ONE unified slot (0..SLOT_TOTAL-1).
 * Returns 1 if value changed, 0 if unchanged, -1 on USB error. */
int  fuji_poll_one_prop(fuji_cam_t *cam, int slot);

/* Poll camera-body REC status via 0xD284 (elapsed) and 0xD285 (remaining).
 * Returns 1 if recording state changed, 0 if unchanged, -1 on USB error. */
int  fuji_poll_rec_state(fuji_cam_t *cam);

/* Poll camera battery percentage (0x5001 / 0xD36B). Returns 1 if changed, 0 unchanged, -1 USB err. */
int  fuji_poll_battery(fuji_cam_t *cam);

/* Re-query Kelvin (0xD26F/0xD017) descriptor on demand (needed when switching WB -> K). */
int  fuji_refresh_kelvin(fuji_cam_t *cam);

/* Step a unified property slot (0..SLOT_TOTAL-1) (+1 or -1) and write via 0x1016.
 * Kelvin steps by +-100K cleanly across full 2500..10000K range. */
int  fuji_step_prop(fuji_cam_t *cam, int slot, int delta, char *msg, size_t msg_sz);

/* Reset WB Shift R=0 and B=0 cleanly. */
int  fuji_reset_wb_shift(fuji_cam_t *cam, char *msg, size_t msg_sz);

/* Directly set WB Shift (target_r, target_b in -9..+9); only writes axes that changed. */
int  fuji_set_wb_shift_pair(fuji_cam_t *cam, int32_t target_r, int32_t target_b,
                            char *msg, size_t msg_sz);

/* Toggle Live View stream off/on cleanly so camera body controls run at 100% native speed. */
int  fuji_pause_liveview(fuji_cam_t *cam, char *msg, size_t msg_sz);
int  fuji_resume_liveview(fuji_cam_t *cam, char *msg, size_t msg_sz);

/* Toggle movie recording start/stop. */
int  fuji_toggle_rec(fuji_cam_t *cam, char *msg, size_t msg_sz);

/* Cycle camera-reported LV_QUAL enum values.
 * Returns 0 if changed, 2 if camera has no alternate LV_QUAL in current mode, 1 error, -1 USB err. */
int  fuji_toggle_lv_quality(fuji_cam_t *cam, char *msg, size_t msg_sz);

bool fuji_has_op(const fuji_cam_t *cam, uint16_t op);

void fuji_format_prop_value(int slot, uint16_t prop_code, uint16_t data_type,
                            uint32_t raw_val, char *out, size_t out_sz);

void fuji_format_shutter_str(const char *raw, char *out, size_t out_sz);

/* Parse Fujifilm elapsed/remaining recording string ("12", "00:12", "01:02:03") -> seconds, or -1. */
int  fuji_parse_time_str(const char *s);

/* Helper: get signed int value of a prop (for WB Shift R/B grid). */
int32_t fuji_prop_signed_val(const fuji_prop_t *pr);

#ifdef __cplusplus
}
#endif

#endif /* PTP_FUJI_H */
