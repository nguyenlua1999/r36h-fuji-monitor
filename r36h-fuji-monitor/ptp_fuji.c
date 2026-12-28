#define _GNU_SOURCE
#include "ptp_fuji.h"

#include <ctype.h>
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Minimal libusb-1.0 ABI structs (aarch64 Linux) ---- */
typedef struct libusb_context libusb_context;
typedef struct libusb_device libusb_device;
typedef struct libusb_device_handle libusb_device_handle;

struct my_endpoint_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
    uint8_t  bRefresh;
    uint8_t  bSynchAddress;
    const unsigned char *extra;
    int extra_length;
};

struct my_interface_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bInterfaceNumber;
    uint8_t  bAlternateSetting;
    uint8_t  bNumEndpoints;
    uint8_t  bInterfaceClass;
    uint8_t  bInterfaceSubClass;
    uint8_t  bInterfaceProtocol;
    uint8_t  iInterface;
    const struct my_endpoint_desc *endpoint;
    const unsigned char *extra;
    int extra_length;
};

struct my_interface {
    const struct my_interface_desc *altsetting;
    int num_altsetting;
};

struct my_config_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  MaxPower;
    const struct my_interface *interface;
    const unsigned char *extra;
    int extra_length;
};

struct my_device_desc {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
};

typedef struct {
    int  (*init)(libusb_context **);
    void (*exit)(libusb_context *);
    ssize_t (*get_device_list)(libusb_context *, libusb_device ***);
    void (*free_device_list)(libusb_device **, int);
    int  (*get_device_descriptor)(libusb_device *, struct my_device_desc *);
    int  (*get_active_config_descriptor)(libusb_device *, struct my_config_desc **);
    void (*free_config_descriptor)(struct my_config_desc *);
    int  (*open)(libusb_device *, libusb_device_handle **);
    void (*close)(libusb_device_handle *);
    int  (*claim_interface)(libusb_device_handle *, int);
    int  (*release_interface)(libusb_device_handle *, int);
    int  (*bulk_transfer)(libusb_device_handle *, unsigned char, unsigned char *,
                          int, int *, unsigned int);
    int  (*clear_halt)(libusb_device_handle *, unsigned char);
    const char *(*error_name)(int);
} usb_api_t;

static usb_api_t g_usb;
static FILE *g_log = NULL;

/* ---- PTP Constants ---- */
#define PTP_CT_CMD   1
#define PTP_CT_DATA  2
#define PTP_CT_RESP  3

#define PTP_OC_GET_DEVICE_INFO        0x1001
#define PTP_OC_OPEN_SESSION           0x1002
#define PTP_OC_CLOSE_SESSION          0x1003
#define PTP_OC_GET_OBJECT_INFO        0x1008
#define PTP_OC_GET_OBJECT             0x1009
#define PTP_OC_DELETE_OBJECT          0x100B
#define PTP_OC_INITIATE_CAPTURE       0x100E
#define PTP_OC_GET_DEV_PROP_DESC      0x1014
#define PTP_OC_GET_DEV_PROP_VALUE     0x1015
#define PTP_OC_SET_DEV_PROP_VALUE     0x1016
#define PTP_OC_TERMINATE_OPEN_CAPTURE 0x1018
#define PTP_OC_INITIATE_OPEN_CAPTURE  0x101C

#define FUJI_OC_REC_START             0x9020
#define FUJI_OC_REC_STOP              0x9021

#define PTP_PC_BATTERY_LEVEL          0x5001
#define FUJI_PC_LV_IMAGE_SIZE         0xD173
#define FUJI_PC_LV_IMAGE_QUALITY      0xD174
#define FUJI_PC_PRIORITY_MODE         0xD207
#define FUJI_PC_MOVIE_REC             0xD208
#define FUJI_PC_MOVIE_ELAPSED_SEC     0xD284
#define FUJI_PC_MOVIE_REMAIN_SEC      0xD285
#define FUJI_PC_BATTERY_PERCENT       0xD36B

#define PTP_RC_OK                     0x2001
#define PTP_RC_INVALID_OBJECT_HANDLE  0x2009
#define PTP_RC_ACCESS_DENIED          0x200F
#define PTP_RC_DEVICE_BUSY            0x2019
#define PTP_RC_NO_VALID_OBJECT_INFO   0x201A
#define PTP_RC_SESSION_ALREADY_OPEN   0x201E

#define PTP_DTC_INT8    0x0001
#define PTP_DTC_UINT8   0x0002
#define PTP_DTC_INT16   0x0003
#define PTP_DTC_UINT16  0x0004
#define PTP_DTC_INT32   0x0005
#define PTP_DTC_UINT32  0x0006
#define PTP_DTC_STR     0xFFFF

#define RX_BUFFER_CAPACITY (2u * 1024u * 1024u)

/* ---- Logging ---- */
void fuji_log_open(const char *path) {
    if (g_log) return;
    g_log = fopen(path, "a");
    if (g_log) {
        fuji_log("===== fuji-monitor v14 session started =====");
    }
}

void fuji_log(const char *fmt, ...) {
    if (!g_log) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tmv;
    localtime_r(&ts.tv_sec, &tmv);
    fprintf(g_log, "[%02d:%02d:%02d.%03ld] ",
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ts.tv_nsec / 1000000L);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

void fuji_log_close(void) {
    if (g_log) {
        fuji_log("===== fuji-monitor v14 session ended =====");
        fclose(g_log);
        g_log = NULL;
    }
}

/* ---- Little-endian helpers ---- */
static inline uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}
static inline void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static size_t dtc_size(uint16_t dtc) {
    switch (dtc) {
        case PTP_DTC_INT8:
        case PTP_DTC_UINT8:  return 1;
        case PTP_DTC_INT16:
        case PTP_DTC_UINT16: return 2;
        case PTP_DTC_INT32:
        case PTP_DTC_UINT32: return 4;
        default:             return 0;
    }
}

static bool dtc_is_signed(uint16_t dtc) {
    return (dtc == PTP_DTC_INT8 || dtc == PTP_DTC_INT16 || dtc == PTP_DTC_INT32);
}

static int32_t dtc_to_i32(uint32_t raw, uint16_t dtc) {
    switch (dtc) {
        case PTP_DTC_INT8:  return (int32_t)(int8_t)(raw & 0xFFu);
        case PTP_DTC_INT16: return (int32_t)(int16_t)(raw & 0xFFFFu);
        case PTP_DTC_INT32: return (int32_t)raw;
        default:            return (int32_t)raw;
    }
}

static uint32_t i32_to_dtc_masked(int32_t v, uint16_t dtc) {
    size_t sz = dtc_size(dtc);
    if (sz == 1) return (uint32_t)v & 0xFFu;
    if (sz == 2) return (uint32_t)v & 0xFFFFu;
    return (uint32_t)v;
}

int32_t fuji_prop_signed_val(const fuji_prop_t *pr) {
    if (!pr || !pr->available) return 0;
    return dtc_is_signed(pr->data_type) ? dtc_to_i32(pr->current_val, pr->data_type)
                                        : (int32_t)(int16_t)(pr->current_val & 0xFFFFu);
}

static uint32_t rd_dtc(const uint8_t *p, size_t avail, uint16_t dtc, size_t *off) {
    size_t sz = dtc_size(dtc);
    if (sz == 0 || *off + sz > avail) return 0;
    uint32_t v = 0;
    if (sz == 1)      v = p[*off];
    else if (sz == 2) v = rd_u16(p + *off);
    else if (sz == 4) v = rd_u32(p + *off);
    *off += sz;
    return v;
}

static size_t rd_ptp_str(const uint8_t *p, size_t avail, size_t off, char *out, size_t out_sz) {
    if (off >= avail) {
        if (out && out_sz) out[0] = '\0';
        return avail;
    }
    uint8_t nchars = p[off++];
    size_t pos = 0;
    for (uint8_t i = 0; i < nchars && off + 2 <= avail; i++) {
        uint16_t ch = rd_u16(p + off);
        off += 2;
        if (ch == 0) continue;
        if (out && pos + 1 < out_sz) {
            out[pos++] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '?';
        }
    }
    if (out && out_sz) out[pos] = '\0';
    return off;
}

static size_t wr_ptp_str(const char *s, uint8_t *out, size_t out_cap) {
    size_t slen = strlen(s);
    size_t nchars = slen + 1;
    if (nchars > 255) nchars = 255;
    size_t need = 1 + nchars * 2;
    if (need > out_cap) return 0;
    out[0] = (uint8_t)nchars;
    for (size_t i = 0; i < nchars - 1; i++) {
        wr_u16(out + 1 + i * 2, (uint16_t)(unsigned char)s[i]);
    }
    wr_u16(out + 1 + (nchars - 1) * 2, 0);
    return need;
}

static void trim_inplace(char *s) {
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void set_err(fuji_cam_t *cam, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cam->last_error, sizeof(cam->last_error), fmt, ap);
    va_end(ap);
    fuji_log("ERR: %s", cam->last_error);
}

static fuji_prop_t *slot_ptr(fuji_cam_t *cam, int slot) {
    if (slot >= 0 && slot < PROP_COUNT) return &cam->props[slot];
    if (slot >= SLOT_WB_KELVIN && slot < SLOT_TOTAL) {
        return &cam->wb_props[slot - SLOT_WB_KELVIN];
    }
    return NULL;
}

/* ---- Dynamic libusb load ---- */
static int load_libusb(fuji_cam_t *cam) {
    if (cam->libusb_so) return 0;
    cam->libusb_so = dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!cam->libusb_so) {
        cam->libusb_so = dlopen("/lib/aarch64-linux-gnu/libusb-1.0.so.0", RTLD_NOW | RTLD_LOCAL);
    }
    if (!cam->libusb_so) {
        set_err(cam, "dlopen libusb-1.0 failed: %s", dlerror());
        return -1;
    }

#define LOAD_SYM(field, sym) \
    do { \
        *(void **)(&g_usb.field) = dlsym(cam->libusb_so, sym); \
        if (!g_usb.field) { \
            set_err(cam, "dlsym %s failed", sym); \
            dlclose(cam->libusb_so); \
            cam->libusb_so = NULL; \
            return -1; \
        } \
    } while (0)

    LOAD_SYM(init, "libusb_init");
    LOAD_SYM(exit, "libusb_exit");
    LOAD_SYM(get_device_list, "libusb_get_device_list");
    LOAD_SYM(free_device_list, "libusb_free_device_list");
    LOAD_SYM(get_device_descriptor, "libusb_get_device_descriptor");
    LOAD_SYM(get_active_config_descriptor, "libusb_get_active_config_descriptor");
    LOAD_SYM(free_config_descriptor, "libusb_free_config_descriptor");
    LOAD_SYM(open, "libusb_open");
    LOAD_SYM(close, "libusb_close");
    LOAD_SYM(claim_interface, "libusb_claim_interface");
    LOAD_SYM(release_interface, "libusb_release_interface");
    LOAD_SYM(bulk_transfer, "libusb_bulk_transfer");
    LOAD_SYM(clear_halt, "libusb_clear_halt");
    LOAD_SYM(error_name, "libusb_error_name");
#undef LOAD_SYM
    return 0;
}

static void init_prop_labels(fuji_cam_t *cam) {
    static const char *const short_lbl[PROP_COUNT] = { "F", "SS", "ISO", "WB" };
    static const char *const long_lbl[PROP_COUNT]  = { "APERTURE", "SHUTTER", "ISO", "WB" };
    for (int i = 0; i < PROP_COUNT; i++) {
        memset(&cam->props[i], 0, sizeof(cam->props[i]));
        cam->props[i].label = short_lbl[i];
        cam->props[i].long_label = long_lbl[i];
        cam->props[i].current_idx = -1;
        snprintf(cam->props[i].display, sizeof(cam->props[i].display), "--");
    }

    static const char *const wb_short[WB_EXTRA_COUNT] = { "K", "R", "B" };
    static const char *const wb_long[WB_EXTRA_COUNT]  = { "KELVIN", "SHIFT R", "SHIFT B" };
    for (int i = 0; i < WB_EXTRA_COUNT; i++) {
        memset(&cam->wb_props[i], 0, sizeof(cam->wb_props[i]));
        cam->wb_props[i].label = wb_short[i];
        cam->wb_props[i].long_label = wb_long[i];
        cam->wb_props[i].current_idx = -1;
        snprintf(cam->wb_props[i].display, sizeof(cam->wb_props[i].display), "--");
    }
}

int fuji_init(fuji_cam_t *cam) {
    memset(cam, 0, sizeof(*cam));
    init_prop_labels(cam);
    cam->lv_qual_val = 2;
    cam->cam_bat_pct = -1;
    cam->rx_buf = (uint8_t *)malloc(RX_BUFFER_CAPACITY);
    if (!cam->rx_buf) {
        set_err(cam, "OOM allocating RX buffer");
        return -1;
    }
    cam->rx_cap = RX_BUFFER_CAPACITY;
    if (load_libusb(cam) != 0) {
        free(cam->rx_buf);
        cam->rx_buf = NULL;
        return -1;
    }
    int rc = g_usb.init((libusb_context **)&cam->usb_ctx);
    if (rc != 0) {
        set_err(cam, "libusb_init failed: %s (%d)", g_usb.error_name(rc), rc);
        cam->usb_ctx = NULL;
        return -1;
    }
    return 0;
}

void fuji_shutdown(fuji_cam_t *cam) {
    fuji_disconnect(cam);
    if (cam->usb_ctx) {
        g_usb.exit((libusb_context *)cam->usb_ctx);
        cam->usb_ctx = NULL;
    }
    if (cam->rx_buf) {
        free(cam->rx_buf);
        cam->rx_buf = NULL;
    }
    if (cam->libusb_so) {
        dlclose(cam->libusb_so);
        cam->libusb_so = NULL;
    }
}

bool fuji_has_op(const fuji_cam_t *cam, uint16_t op) {
    for (int i = 0; i < cam->num_ops; i++) {
        if (cam->ops[i] == op) return true;
    }
    return false;
}

/* ---- Core PTP Transaction ---- */
static int ptp_tx(fuji_cam_t *cam,
                  uint16_t op,
                  const uint32_t *params, int nparams,
                  const uint8_t *out_data, size_t out_len,
                  bool expect_in_data,
                  uint32_t timeout_ms,
                  uint16_t *resp_code) {
    if (!cam->usb_handle) return -1;
    if (nparams > 5) return -1;

    cam->rx_len = 0;
    *resp_code = 0;

    uint32_t tid = cam->tx_id++;
    uint8_t cmd[32];
    uint32_t cmd_len = (uint32_t)(12 + 4 * nparams);
    wr_u32(cmd + 0, cmd_len);
    wr_u16(cmd + 4, PTP_CT_CMD);
    wr_u16(cmd + 6, op);
    wr_u32(cmd + 8, tid);
    for (int i = 0; i < nparams; i++) {
        wr_u32(cmd + 12 + 4 * i, params[i]);
    }

    int sent = 0;
    int rc = g_usb.bulk_transfer((libusb_device_handle *)cam->usb_handle,
                                 cam->ep_out, cmd, (int)cmd_len, &sent, timeout_ms);
    if (rc != 0 || sent != (int)cmd_len) {
        fuji_log("PTP CMD 0x%04x send err: rc=%d (%s) sent=%d/%u",
                 op, rc, g_usb.error_name(rc), sent, cmd_len);
        return -1;
    }

    if (out_data && out_len > 0) {
        uint8_t dbuf[128];
        size_t total = 12 + out_len;
        uint8_t *p = (total <= sizeof(dbuf)) ? dbuf : (uint8_t *)malloc(total);
        if (!p) return -1;
        wr_u32(p + 0, (uint32_t)total);
        wr_u16(p + 4, PTP_CT_DATA);
        wr_u16(p + 6, op);
        wr_u32(p + 8, tid);
        memcpy(p + 12, out_data, out_len);
        sent = 0;
        rc = g_usb.bulk_transfer((libusb_device_handle *)cam->usb_handle,
                                 cam->ep_out, p, (int)total, &sent, timeout_ms);
        if (p != dbuf) free(p);
        if (rc != 0 || sent != (int)total) {
            fuji_log("PTP DATA OUT 0x%04x err: rc=%d (%s) sent=%d/%zu",
                     op, rc, g_usb.error_name(rc), sent, total);
            return -1;
        }
    }

    uint8_t pkt[16384];
    bool got_resp = false;
    int empty_reads = 0;

    for (int iter = 0; iter < 16 && !got_resp; iter++) {
        int got = 0;
        rc = g_usb.bulk_transfer((libusb_device_handle *)cam->usb_handle,
                                 cam->ep_in, pkt, (int)sizeof(pkt), &got, timeout_ms);
        if (rc != 0) {
            fuji_log("PTP RX 0x%04x err: rc=%d (%s)", op, rc, g_usb.error_name(rc));
            return -1;
        }
        if (got == 0) {
            if (++empty_reads > 8) return -1;
            continue;
        }
        if (got < 12) {
            fuji_log("PTP RX 0x%04x short header: %d bytes", op, got);
            return -1;
        }

        uint32_t clen  = rd_u32(pkt + 0);
        uint16_t ctype = rd_u16(pkt + 4);
        uint16_t ccode = rd_u16(pkt + 6);

        if (ctype == PTP_CT_DATA) {
            size_t payload_total = (clen >= 12) ? (size_t)(clen - 12) : 0;
            size_t first_copy = (size_t)(got - 12);
            size_t take = first_copy;
            if (payload_total > 0 && take > payload_total) take = payload_total;

            if (expect_in_data && take > 0) {
                size_t copy_n = (take <= cam->rx_cap) ? take : cam->rx_cap;
                memcpy(cam->rx_buf, pkt + 12, copy_n);
                cam->rx_len = copy_n;
            }

            size_t recvd = first_copy;
            while (recvd < payload_total) {
                size_t remain = payload_total - recvd;
                if (expect_in_data && recvd < cam->rx_cap) {
                    size_t dst_space = cam->rx_cap - recvd;
                    size_t ask = (remain < dst_space) ? remain : dst_space;
                    if (ask > 131072) ask = 131072;
                    int n = 0;
                    rc = g_usb.bulk_transfer((libusb_device_handle *)cam->usb_handle,
                                             cam->ep_in, cam->rx_buf + recvd, (int)ask,
                                             &n, timeout_ms);
                    if (rc != 0) {
                        fuji_log("PTP DATA IN 0x%04x err: rc=%d (%s) recvd=%zu/%zu",
                                 op, rc, g_usb.error_name(rc), recvd, payload_total);
                        return -1;
                    }
                    if (n == 0) {
                        if (++empty_reads > 8) return -1;
                        continue;
                    }
                    recvd += (size_t)n;
                    cam->rx_len = recvd;
                } else {
                    size_t ask = (remain < sizeof(pkt)) ? remain : sizeof(pkt);
                    int n = 0;
                    rc = g_usb.bulk_transfer((libusb_device_handle *)cam->usb_handle,
                                             cam->ep_in, pkt, (int)ask, &n, timeout_ms);
                    if (rc != 0) return -1;
                    if (n == 0) {
                        if (++empty_reads > 8) return -1;
                        continue;
                    }
                    recvd += (size_t)n;
                }
            }

            if (first_copy > payload_total && (first_copy - payload_total) >= 12) {
                const uint8_t *rp = pkt + 12 + payload_total;
                if (rd_u16(rp + 4) == PTP_CT_RESP) {
                    *resp_code = rd_u16(rp + 6);
                    got_resp = true;
                }
            }
        } else if (ctype == PTP_CT_RESP) {
            *resp_code = ccode;
            got_resp = true;
        } else {
            fuji_log("PTP 0x%04x unexpected ctype=%u code=0x%04x len=%u",
                     op, ctype, ccode, clen);
        }
    }

    return got_resp ? 0 : -1;
}

static int ptp_set_prop_bytes(fuji_cam_t *cam, uint16_t prop_code,
                              const uint8_t *val, size_t len, uint16_t *rc_out) {
    uint32_t param = prop_code;
    return ptp_tx(cam, PTP_OC_SET_DEV_PROP_VALUE, &param, 1, val, len, false, 1500, rc_out);
}

static int ptp_set_prop_dtc(fuji_cam_t *cam, uint16_t prop_code, uint16_t dtc,
                            uint32_t val, uint16_t *rc_out) {
    uint8_t buf[4];
    size_t sz = dtc_size(dtc);
    if (sz == 1)      buf[0] = (uint8_t)(val & 0xFFu);
    else if (sz == 2) wr_u16(buf, (uint16_t)(val & 0xFFFFu));
    else if (sz == 4) wr_u32(buf, val);
    else return -1;
    int rc = ptp_set_prop_bytes(cam, prop_code, buf, sz, rc_out);
    if (rc == 0 && *rc_out == PTP_RC_DEVICE_BUSY) {
        usleep(45000);
        rc = ptp_set_prop_bytes(cam, prop_code, buf, sz, rc_out);
    }
    return rc;
}

static int ptp_set_prop_u16(fuji_cam_t *cam, uint16_t prop_code, uint16_t v, uint16_t *rc_out) {
    return ptp_set_prop_dtc(cam, prop_code, PTP_DTC_UINT16, v, rc_out);
}

static int ptp_set_prop_u32(fuji_cam_t *cam, uint16_t prop_code, uint32_t v, uint16_t *rc_out) {
    return ptp_set_prop_dtc(cam, prop_code, PTP_DTC_UINT32, v, rc_out);
}

/* ---- Connect / Disconnect ---- */
static void parse_device_info(fuji_cam_t *cam) {
    const uint8_t *d = cam->rx_buf;
    size_t len = cam->rx_len;
    if (len < 12) return;
    size_t off = 8;
    off = rd_ptp_str(d, len, off, cam->vendor_desc, sizeof(cam->vendor_desc));
    if (off + 6 > len) return;
    off += 2;
    uint32_t nops = rd_u32(d + off);
    off += 4;
    cam->num_ops = 0;
    for (uint32_t i = 0; i < nops && off + 2 <= len; i++) {
        uint16_t op = rd_u16(d + off);
        off += 2;
        if (cam->num_ops < FUJI_MAX_OPS) {
            cam->ops[cam->num_ops++] = op;
        }
    }
    fuji_log("DeviceInfo: vendor='%s' ops=%d", cam->vendor_desc, cam->num_ops);
}

static void parse_lv_prop_desc(fuji_cam_t *cam, uint16_t code, const char *name,
                               uint32_t *cur_out, uint16_t *dtc_out, bool *wr_out,
                               uint32_t *enum_out, int *enum_cnt_out) {
    *enum_cnt_out = 0;
    *wr_out = false;
    uint32_t p = code;
    uint16_t prc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_DESC, &p, 1, NULL, 0, true, 1000, &prc) != 0 ||
        prc != PTP_RC_OK || cam->rx_len < 6) {
        fuji_log("%s(0x%04x) unavailable prc=0x%04x", name, code, prc);
        return;
    }

    const uint8_t *d = cam->rx_buf;
    size_t len = cam->rx_len;
    size_t off = 2;
    uint16_t dtc = rd_u16(d + off); off += 2;
    uint8_t gs = d[off++];
    size_t sz = dtc_size(dtc);
    if (sz == 0 || off + 2 * sz + 1 > len) return;

    (void)rd_dtc(d, len, dtc, &off); /* factory default */
    uint32_t cur = rd_dtc(d, len, dtc, &off);
    uint8_t form = d[off++];

    *cur_out = cur;
    *dtc_out = dtc;
    *wr_out = (gs == 1);

    char list_str[160] = {0};
    size_t lp = 0;
    if (form == 1 && off + 3 * sz <= len) {
        uint32_t rmin = rd_dtc(d, len, dtc, &off);
        uint32_t rmax = rd_dtc(d, len, dtc, &off);
        uint32_t rstep = rd_dtc(d, len, dtc, &off);
        if (rstep > 0 && rmax >= rmin) {
            for (uint32_t v = rmin; v <= rmax && *enum_cnt_out < FUJI_MAX_LV_ENUM; v += rstep) {
                enum_out[(*enum_cnt_out)++] = v;
                lp += (size_t)snprintf(list_str + lp, sizeof(list_str) - lp, "%s%u", lp ? "," : "", v);
                if (rmax - v < rstep) break;
            }
        }
    } else if (form == 2 && off + 2 <= len) {
        uint16_t cnt = rd_u16(d + off); off += 2;
        for (uint16_t i = 0; i < cnt && off + sz <= len && *enum_cnt_out < FUJI_MAX_LV_ENUM; i++) {
            uint32_t v = rd_dtc(d, len, dtc, &off);
            enum_out[(*enum_cnt_out)++] = v;
            lp += (size_t)snprintf(list_str + lp, sizeof(list_str) - lp, "%s%u", lp ? "," : "", v);
        }
    }

    fuji_log("%s(0x%04x) dtc=0x%04x gs=%u cur=%u form=%u enum=[%s]",
             name, code, dtc, gs, cur, form, list_str);
}

static void init_lv_quality(fuji_cam_t *cam) {
    parse_lv_prop_desc(cam, FUJI_PC_LV_IMAGE_SIZE, "LV_SIZE",
                       &cam->lv_size_val, &cam->lv_size_dtc, &cam->lv_size_writable,
                       cam->lv_size_enum, &cam->lv_size_enum_cnt);
    parse_lv_prop_desc(cam, FUJI_PC_LV_IMAGE_QUALITY, "LV_QUAL",
                       &cam->lv_qual_val, &cam->lv_qual_dtc, &cam->lv_qual_writable,
                       cam->lv_qual_enum, &cam->lv_qual_enum_cnt);

    /* Ensure LV_SIZE is at its max supported value for crispest frames! */
    if (cam->lv_size_writable && cam->lv_size_enum_cnt > 1) {
        uint32_t best = cam->lv_size_val;
        for (int i = 0; i < cam->lv_size_enum_cnt; i++) {
            if (cam->lv_size_enum[i] > best) best = cam->lv_size_enum[i];
        }
        if (best != cam->lv_size_val) {
            uint16_t wrc = 0;
            if (ptp_set_prop_dtc(cam, FUJI_PC_LV_IMAGE_SIZE, cam->lv_size_dtc, best, &wrc) == 0 && wrc == PTP_RC_OK) {
                fuji_log("Upgraded LV_SIZE %u -> %u", cam->lv_size_val, best);
                cam->lv_size_val = best;
            }
        }
    }
}

/* Strictly cycle camera-reported LV_QUAL enum values (fixes 0xA002 error on R2!) */
int fuji_toggle_lv_quality(fuji_cam_t *cam, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    if (!cam->lv_qual_writable || cam->lv_qual_locked || cam->lv_qual_enum_cnt <= 1) {
        return 2;
    }

    int cur_i = 0;
    for (int i = 0; i < cam->lv_qual_enum_cnt; i++) {
        if (cam->lv_qual_enum[i] == cam->lv_qual_val) { cur_i = i; break; }
    }

    for (int tries = 1; tries < cam->lv_qual_enum_cnt; tries++) {
        int ni = (cur_i + tries) % cam->lv_qual_enum_cnt;
        uint32_t next = cam->lv_qual_enum[ni];
        uint16_t prc = 0;
        if (ptp_set_prop_dtc(cam, FUJI_PC_LV_IMAGE_QUALITY, cam->lv_qual_dtc, next, &prc) != 0) {
            return -1;
        }
        fuji_log("Toggle LV_QUAL %u -> %u prc=0x%04x", cam->lv_qual_val, next, prc);
        if (prc == PTP_RC_OK) {
            cam->lv_qual_val = next;
            if (msg) snprintf(msg, msg_sz, "CAM LV_QUAL: Q%u", next);
            return 0;
        }
    }
    cam->lv_qual_locked = true;
    fuji_log("LV_QUAL locked by camera in current mode -> R2 switches display sharpen");
    return 2;
}

static int parse_bat_str(const char *s) {
    if (!s || !s[0]) return -1;
    /* XControl splits 0xD36B on ',' and takes element [0] (e.g. "85,..." -> 85) */
    const char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!isdigit((unsigned char)*p)) return -1;
    int val = 0;
    while (isdigit((unsigned char)*p)) {
        val = val * 10 + (*p - '0');
        p++;
    }
    return (val >= 0 && val <= 100) ? val : -1;
}

/* ---- Camera Battery (0x5001 BatteryLevel, fallback 0xD36B STR) ---- */
static void init_camera_battery(fuji_cam_t *cam) {
    cam->cam_bat_pct = -1;
    cam->cam_bat_prop = 0;
    cam->cam_bat_dtc = 0;
    cam->cam_bat_max = 100;

    /* 1. Try standard PTP 0x5001 via GetDevicePropDesc (0x1014) */
    uint32_t p = PTP_PC_BATTERY_LEVEL;
    uint16_t prc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_DESC, &p, 1, NULL, 0, true, 1000, &prc) == 0) {
        fuji_log("Battery 0x5001 desc: prc=0x%04x len=%zu", prc, cam->rx_len);
        if (prc == PTP_RC_OK && cam->rx_len >= 6) {
            const uint8_t *d = cam->rx_buf;
            size_t len = cam->rx_len;
            size_t off = 2;
            uint16_t dtc = rd_u16(d + off); off += 2;
            off++; /* get_set */
            size_t sz = dtc_size(dtc);
            if (sz > 0 && off + 2 * sz <= len) {
                (void)rd_dtc(d, len, dtc, &off);
                uint32_t cur = rd_dtc(d, len, dtc, &off);
                uint32_t vmax = 0;
                if (off < len) {
                    uint8_t form = d[off++];
                    if (form == 1 && off + 3 * sz <= len) {
                        (void)rd_dtc(d, len, dtc, &off);
                        vmax = rd_dtc(d, len, dtc, &off);
                        (void)rd_dtc(d, len, dtc, &off);
                    } else if (form == 2 && off + 2 <= len) {
                        uint16_t cnt = rd_u16(d + off); off += 2;
                        for (uint16_t i = 0; i < cnt && off + sz <= len; i++) {
                            uint32_t v = rd_dtc(d, len, dtc, &off);
                            if (v > vmax) vmax = v;
                        }
                    }
                }
                int pct = (vmax >= 1 && vmax <= 10) ? (int)(cur * 100u / vmax) : (int)cur;
                fuji_log("Battery 0x5001 parsed: dtc=0x%04x cur=%u vmax=%u -> %d%%", dtc, cur, vmax, pct);
                if (pct >= 0 && pct <= 100) {
                    cam->cam_bat_prop = PTP_PC_BATTERY_LEVEL;
                    cam->cam_bat_dtc = dtc;
                    cam->cam_bat_max = (vmax >= 1 && vmax <= 10) ? (int)vmax : 100;
                    cam->cam_bat_pct = pct;
                    return;
                }
            }
        }
    }

    /* 2. Try Fujifilm 0xD36B via GetDevicePropValue (0x1015) — PTP_DTC_STR "85,..."! */
    p = FUJI_PC_BATTERY_PERCENT;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_VALUE, &p, 1, NULL, 0, true, 1000, &prc) == 0) {
        fuji_log("Battery 0xD36B val: prc=0x%04x len=%zu", prc, cam->rx_len);
        if (prc == PTP_RC_OK && cam->rx_len > 0) {
            if (cam->rx_len >= 3 && (size_t)(1 + cam->rx_buf[0] * 2u) == cam->rx_len) {
                char s[48] = {0};
                rd_ptp_str(cam->rx_buf, cam->rx_len, 0, s, sizeof(s));
                int pct = parse_bat_str(s);
                fuji_log("Battery 0xD36B STR='%s' -> %d%%", s, pct);
                if (pct >= 0 && pct <= 100) {
                    cam->cam_bat_prop = FUJI_PC_BATTERY_PERCENT;
                    cam->cam_bat_dtc = PTP_DTC_STR;
                    cam->cam_bat_max = 100;
                    cam->cam_bat_pct = pct;
                    return;
                }
            } else {
                uint32_t cur = 0;
                if (cam->rx_len == 1)      cur = cam->rx_buf[0];
                else if (cam->rx_len == 2) cur = rd_u16(cam->rx_buf);
                else if (cam->rx_len == 4) cur = rd_u32(cam->rx_buf);
                fuji_log("Battery 0xD36B raw_int=%u (len=%zu)", cur, cam->rx_len);
                if (cur <= 100u && (cam->rx_len == 1 || cam->rx_len == 2 || cam->rx_len == 4)) {
                    cam->cam_bat_prop = FUJI_PC_BATTERY_PERCENT;
                    cam->cam_bat_dtc = (cam->rx_len == 1) ? PTP_DTC_UINT8
                                     : (cam->rx_len == 2) ? PTP_DTC_UINT16 : PTP_DTC_UINT32;
                    cam->cam_bat_max = 100;
                    cam->cam_bat_pct = (int)cur;
                    return;
                }
            }
        }
    }

    fuji_log("Battery prop unavailable (0x5001 & 0xD36B)");
}

int fuji_poll_battery(fuji_cam_t *cam) {
    if (!cam->connected) return 0;
    if (cam->cam_bat_prop == 0) {
        init_camera_battery(cam);
        return (cam->cam_bat_pct >= 0) ? 1 : 0;
    }

    uint32_t p = cam->cam_bat_prop;
    uint16_t grc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_VALUE, &p, 1, NULL, 0, true, 400, &grc) != 0) {
        return -1;
    }
    if (grc != PTP_RC_OK) return 0;

    int pct = -1;
    if (cam->cam_bat_dtc == PTP_DTC_STR) {
        if (cam->rx_len >= 3 && (size_t)(1 + cam->rx_buf[0] * 2u) == cam->rx_len) {
            char s[48] = {0};
            rd_ptp_str(cam->rx_buf, cam->rx_len, 0, s, sizeof(s));
            pct = parse_bat_str(s);
        }
    } else {
        size_t sz = dtc_size(cam->cam_bat_dtc);
        if (sz == 0 || cam->rx_len < sz) return 0;
        size_t o = 0;
        uint32_t cur = rd_dtc(cam->rx_buf, cam->rx_len, cam->cam_bat_dtc, &o);
        pct = (cam->cam_bat_max >= 1 && cam->cam_bat_max <= 10)
              ? (int)(cur * 100u / (uint32_t)cam->cam_bat_max)
              : (int)cur;
    }

    if (pct >= 0 && pct <= 100 && pct != cam->cam_bat_pct) {
        cam->cam_bat_pct = pct;
        fuji_log("Camera battery updated: %d%% (prop=0x%04x)", pct, cam->cam_bat_prop);
        return 1;
    }
    return 0;
}

int fuji_connect(fuji_cam_t *cam) {
    fuji_disconnect(cam);
    if (!cam->usb_ctx) return -1;

    libusb_device **list = NULL;
    ssize_t cnt = g_usb.get_device_list((libusb_context *)cam->usb_ctx, &list);
    if (cnt < 0) {
        set_err(cam, "libusb_get_device_list err=%zd", cnt);
        return -1;
    }

    int rc = -1;
    for (ssize_t i = 0; i < cnt; i++) {
        struct my_device_desc dd;
        if (g_usb.get_device_descriptor(list[i], &dd) != 0) continue;
        if (dd.idVendor != FUJI_VID) continue;

        struct my_config_desc *cfg = NULL;
        if (g_usb.get_active_config_descriptor(list[i], &cfg) != 0) continue;

        int found_intf = -1;
        uint8_t ep_in = 0, ep_out = 0;
        for (int j = 0; j < cfg->bNumInterfaces && found_intf < 0; j++) {
            const struct my_interface *intf = &cfg->interface[j];
            if (intf->num_altsetting < 1) continue;
            const struct my_interface_desc *alt = &intf->altsetting[0];
            if (alt->bInterfaceClass != 0x06) continue;
            for (int k = 0; k < alt->bNumEndpoints; k++) {
                const struct my_endpoint_desc *ep = &alt->endpoint[k];
                if ((ep->bmAttributes & 0x03) == 2) {
                    if (ep->bEndpointAddress & 0x80) ep_in = ep->bEndpointAddress;
                    else ep_out = ep->bEndpointAddress;
                }
            }
            if (ep_in && ep_out) found_intf = alt->bInterfaceNumber;
        }
        g_usb.free_config_descriptor(cfg);

        if (found_intf < 0) {
            if (dd.idProduct == 0x02f6) {
                set_err(cam, "X-S20 in WEBCAM mode (switch to USB TETHER SHOOTING AUTO)");
            }
            continue;
        }

        libusb_device_handle *h = NULL;
        int orc = g_usb.open(list[i], &h);
        if (orc != 0) {
            set_err(cam, "Cannot open 04cb:%04x: %s (%d)", dd.idProduct, g_usb.error_name(orc), orc);
            continue;
        }
        int crc = g_usb.claim_interface(h, found_intf);
        if (crc != 0) {
            set_err(cam, "claim_interface(%d) failed: %s", found_intf, g_usb.error_name(crc));
            g_usb.close(h);
            continue;
        }

        cam->usb_handle = h;
        cam->intf_num = found_intf;
        cam->ep_in = ep_in;
        cam->ep_out = ep_out;
        cam->usb_pid = dd.idProduct;
        cam->tx_id = 0;
        rc = 0;
        fuji_log("Opened Fujifilm 04cb:%04x intf=%d in=0x%02x out=0x%02x",
                 dd.idProduct, found_intf, ep_in, ep_out);
        break;
    }

    g_usb.free_device_list(list, 1);
    if (rc != 0) {
        if (cam->last_error[0] == '\0') {
            snprintf(cam->last_error, sizeof(cam->last_error),
                     "Waiting for Fujifilm X-S20 (USB TETHER AUTO)...");
        }
        return -1;
    }

    uint16_t prc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEVICE_INFO, NULL, 0, NULL, 0, true, 3000, &prc) == 0 &&
        prc == PTP_RC_OK) {
        parse_device_info(cam);
    }

    uint32_t sid = 1;
    if (ptp_tx(cam, PTP_OC_OPEN_SESSION, &sid, 1, NULL, 0, false, 3000, &prc) != 0) {
        set_err(cam, "OpenSession USB error");
        fuji_disconnect(cam);
        return -1;
    }
    fuji_log("OpenSession (0x1002) -> 0x%04x", prc);
    if (prc != PTP_RC_OK && prc != PTP_RC_SESSION_ALREADY_OPEN) {
        set_err(cam, "OpenSession failed: 0x%04x", prc);
        fuji_disconnect(cam);
        return -1;
    }

    uint16_t drc = 0;
    ptp_set_prop_u16(cam, FUJI_PC_PRIORITY_MODE, 2, &drc);
    fuji_log("PriorityMode D207 (u16=2) -> 0x%04x", drc);

    cam->connected = true;
    init_lv_quality(cam);
    init_camera_battery(cam);

    uint32_t lv_params[2] = { 0, 0 };
    if (ptp_tx(cam, PTP_OC_INITIATE_OPEN_CAPTURE, lv_params, 2, NULL, 0, false, 3000, &prc) == 0 &&
        prc == PTP_RC_OK) {
        cam->liveview_open = true;
        fuji_log("InitiateOpenCapture(0,0) -> 0x%04x", prc);
    } else {
        fuji_log("InitiateOpenCapture(0,0) -> 0x%04x, trying 0 params", prc);
        if (ptp_tx(cam, PTP_OC_INITIATE_OPEN_CAPTURE, NULL, 0, NULL, 0, false, 3000, &prc) == 0 &&
            prc == PTP_RC_OK) {
            cam->liveview_open = true;
        }
        fuji_log("InitiateOpenCapture() -> 0x%04x", prc);
    }

    cam->lv_fast_mode = true;
    cam->lv_qual_locked = false;
    cam->lv_empty_streak = 0;
    cam->recording = false;
    cam->rec_have_el = false;
    cam->rec_have_rem = false;
    cam->rec_props_seen = false;
    cam->rec_last_tick_ms = 0;
    cam->rec_last_cmd_ms = 0;
    cam->rec_diag_logs = 0;
    cam->last_error[0] = '\0';

    fuji_query_props(cam);
    if (cam->cam_bat_pct < 0) {
        init_camera_battery(cam);
    }
    return 0;
}

void fuji_disconnect(fuji_cam_t *cam) {
    if (cam->usb_handle) {
        uint16_t prc = 0;
        if (cam->liveview_open) {
            uint32_t p[2] = { 0, 0 };
            ptp_tx(cam, PTP_OC_TERMINATE_OPEN_CAPTURE, p, 2, NULL, 0, false, 600, &prc);
            fuji_log("TerminateOpenCapture -> 0x%04x", prc);
            cam->liveview_open = false;
        }
        if (cam->connected) {
            if (ptp_set_prop_u16(cam, FUJI_PC_PRIORITY_MODE, 1, &prc) != 0 || prc != PTP_RC_OK) {
                ptp_set_prop_u32(cam, FUJI_PC_PRIORITY_MODE, 1, &prc);
            }
            fuji_log("Restore D207=1 -> 0x%04x", prc);
            ptp_tx(cam, PTP_OC_CLOSE_SESSION, NULL, 0, NULL, 0, false, 600, &prc);
            fuji_log("CloseSession -> 0x%04x", prc);
        }
        g_usb.release_interface((libusb_device_handle *)cam->usb_handle, cam->intf_num);
        g_usb.close((libusb_device_handle *)cam->usb_handle);
        cam->usb_handle = NULL;
    }
    cam->connected = false;
    cam->liveview_open = false;
    cam->recording = false;
    cam->cam_bat_pct = -1;
    cam->cam_bat_prop = 0;
    cam->rec_have_el = false;
    cam->rec_have_rem = false;
    cam->rec_props_seen = false;
    init_prop_labels(cam);
}

/* ---- Live View Frame Fetch ---- */
int fuji_fetch_liveview(fuji_cam_t *cam, const uint8_t **jpeg_ptr, size_t *jpeg_len) {
    if (!cam->connected) return -1;

    static int s_del_log_count = 0;
    uint32_t h = FUJI_LV_HANDLE;
    uint16_t prc = 0;

    if (!cam->lv_fast_mode) {
        if (ptp_tx(cam, PTP_OC_GET_OBJECT_INFO, &h, 1, NULL, 0, true, 800, &prc) != 0) {
            return -1;
        }
        if (prc == PTP_RC_INVALID_OBJECT_HANDLE ||
            prc == PTP_RC_DEVICE_BUSY ||
            prc == PTP_RC_ACCESS_DENIED ||
            prc == PTP_RC_NO_VALID_OBJECT_INFO) {
            cam->lv_empty_streak++;
            return 1;
        }
        if (prc != PTP_RC_OK) {
            fuji_log("LV GetObjectInfo -> 0x%04x", prc);
            return 1;
        }
    }

    if (ptp_tx(cam, PTP_OC_GET_OBJECT, &h, 1, NULL, 0, true, 1000, &prc) != 0) {
        return -1;
    }

    if (prc != PTP_RC_OK) {
        if (prc == PTP_RC_INVALID_OBJECT_HANDLE ||
            prc == PTP_RC_DEVICE_BUSY ||
            prc == PTP_RC_ACCESS_DENIED ||
            prc == PTP_RC_NO_VALID_OBJECT_INFO) {
            if (++cam->lv_empty_streak == 180 && !cam->recording) {
                fuji_log("LV empty streak=180 (last rc=0x%04x), re-sending 0x101C", prc);
                uint32_t lv_params[2] = { 0, 0 };
                uint16_t prc2 = 0;
                ptp_tx(cam, PTP_OC_INITIATE_OPEN_CAPTURE, lv_params, 2, NULL, 0, false, 1000, &prc2);
                fuji_log("LV re-open 0x101C -> 0x%04x", prc2);
                cam->lv_empty_streak = 0;
            }
            return 1;
        }
        if (cam->lv_fast_mode) {
            fuji_log("LV fast GetObject unexpected -> 0x%04x, switching to 0x1008+0x1009", prc);
            cam->lv_fast_mode = false;
        }
        return 1;
    }

    const uint8_t *buf = cam->rx_buf;
    size_t len = cam->rx_len;

    uint16_t drc = 0;
    int del_usb_rc = ptp_tx(cam, PTP_OC_DELETE_OBJECT, &h, 1, NULL, 0, false, 800, &drc);
    if (s_del_log_count < 3) {
        fuji_log("LV DeleteObject(0x100B) -> usb=%d prc=0x%04x (frame=%zuB)", del_usb_rc, drc, len);
        s_del_log_count++;
    }
    if (del_usb_rc != 0) {
        return -1;
    }

    if (len < 128) return 1;

    size_t soi = len;
    size_t max_scan = (len < 2048) ? (len - 1) : 2048;
    for (size_t i = 0; i < max_scan; i++) {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD8) {
            soi = i;
            break;
        }
    }
    if (soi >= len || len - soi < 128) {
        return 1;
    }

    cam->lv_empty_streak = 0;
    *jpeg_ptr = buf + soi;
    *jpeg_len = len - soi;
    return 0;
}

/* Pause / resume Live View so camera body buttons, dials & menus run at full native speed! */
int fuji_pause_liveview(fuji_cam_t *cam, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    uint16_t prc = 0;
    if (cam->liveview_open) {
        uint32_t p[2] = { 0, 0 };
        int r = ptp_tx(cam, PTP_OC_TERMINATE_OPEN_CAPTURE, p, 2, NULL, 0, false, 600, &prc);
        if (r == 0 && prc != PTP_RC_OK) {
            uint32_t h = 0;
            r = ptp_tx(cam, PTP_OC_TERMINATE_OPEN_CAPTURE, &h, 1, NULL, 0, false, 600, &prc);
        }
        if (r == 0 && prc != PTP_RC_OK) {
            r = ptp_tx(cam, PTP_OC_TERMINATE_OPEN_CAPTURE, NULL, 0, NULL, 0, false, 600, &prc);
        }
        fuji_log("Pause LV TerminateOpenCapture -> usb=%d prc=0x%04x", r, prc);
        if (r != 0) return -1;
        cam->liveview_open = false;
    }
    cam->lv_empty_streak = 0;
    if (msg) snprintf(msg, msg_sz, "CAM CTRL: LV PAUSED (START=RESUME)");
    return 0;
}

int fuji_resume_liveview(fuji_cam_t *cam, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    uint16_t prc = 0;
    uint32_t lv_params[2] = { 0, 0 };
    int r = ptp_tx(cam, PTP_OC_INITIATE_OPEN_CAPTURE, lv_params, 2, NULL, 0, false, 2000, &prc);
    if (r == 0 && prc != PTP_RC_OK) {
        r = ptp_tx(cam, PTP_OC_INITIATE_OPEN_CAPTURE, NULL, 0, NULL, 0, false, 2000, &prc);
    }
    fuji_log("Resume LV InitiateOpenCapture -> usb=%d prc=0x%04x", r, prc);
    if (r != 0) return -1;
    cam->liveview_open = true;
    cam->lv_empty_streak = 0;
    fuji_query_props(cam);
    if (msg) snprintf(msg, msg_sz, "LIVE VIEW RESUMED (24 FPS)");
    return 0;
}

/* ---- Property Formatting ---- */
static const char *wb_label(uint32_t v) {
    switch (v) {
        case 0x0002: return "AWB";
        case 0x8020: return "AWB-W";
        case 0x8021: return "AWB-A";
        case 0x0004: return "DAY";
        case 0x8006: return "SHADE";
        case 0x8001: return "FL1";
        case 0x8002: return "FL2";
        case 0x8003: return "FL3";
        case 0x0006: return "INC";
        case 0x0007: return "FLASH";
        case 0x0008: return "FL";
        case 0x8007: return "K";
        case 0x8008: return "C1";
        case 0x8009: return "C2";
        case 0x800A: return "C3";
        case 0x800B: return "UW";
        case 0x0001: return "MAN";
        default:     return NULL;
    }
}

void fuji_format_shutter_str(const char *raw, char *out, size_t out_sz) {
    if (!raw || !raw[0]) {
        snprintf(out, out_sz, "--");
        return;
    }
    double num = 0.0, den = 0.0;
    if (sscanf(raw, "%lf,%lf", &num, &den) == 2 || sscanf(raw, "%lf/%lf", &num, &den) == 2) {
        if (den > 0.0 && fabs(num - 1.0) < 0.01) {
            long iden = lround(den);
            if (iden >= 1) {
                snprintf(out, out_sz, "1/%ld", iden);
                return;
            }
        }
        if (den > 0.0 && num > 0.0) {
            double sec = num / den;
            if (sec >= 0.4) {
                if (fabs(sec - round(sec)) < 0.05) snprintf(out, out_sz, "%.0fs", sec);
                else snprintf(out, out_sz, "%.1fs", sec);
                return;
            } else {
                long iden = lround(1.0 / sec);
                snprintf(out, out_sz, "1/%ld", iden);
                return;
            }
        }
    }
    snprintf(out, out_sz, "%s", raw);
}

void fuji_format_prop_value(int slot, uint16_t prop_code, uint16_t data_type,
                            uint32_t raw_val, char *out, size_t out_sz) {
    (void)prop_code;
    if (slot == SLOT_APERTURE) {
        if (raw_val == 0xFFFF || raw_val == 0xFFFFFFFFu || raw_val == 0) {
            snprintf(out, out_sz, "AUTO");
        } else {
            double f = (double)raw_val / 100.0;
            if (f >= 10.0 && fabs(f - round(f)) < 0.05) {
                snprintf(out, out_sz, "f/%.0f", f);
            } else {
                snprintf(out, out_sz, "f/%.1f", f);
            }
        }
    } else if (slot == SLOT_SHUTTER) {
        if (raw_val == 0xFFFFFFFFu || raw_val == 0x80000000u) {
            snprintf(out, out_sz, "AUTO");
        } else if (raw_val == 0 || raw_val == 0xFFFF) {
            snprintf(out, out_sz, "BULB");
        } else if (raw_val >= 1000000u) {
            double s = (double)raw_val / 1000000.0;
            snprintf(out, out_sz, (fabs(s - round(s)) < 0.05) ? "%.0fs" : "%.1fs", s);
        } else if (raw_val >= 400000u) {
            double s = (double)raw_val / 1000000.0;
            snprintf(out, out_sz, "%.1fs", s);
        } else {
            double denom = 1000000.0 / (double)raw_val;
            if (denom >= 950.0) {
                snprintf(out, out_sz, "1/%.0f", round(denom / 10.0) * 10.0);
            } else if (denom >= 9.5) {
                snprintf(out, out_sz, "1/%.0f", round(denom));
            } else {
                snprintf(out, out_sz, "1/%.1f", denom);
            }
        }
    } else if (slot == SLOT_ISO) {
        if (raw_val == 0x80000001u) snprintf(out, out_sz, "AUTO1");
        else if (raw_val == 0x80000002u) snprintf(out, out_sz, "AUTO2");
        else if (raw_val == 0x80000003u) snprintf(out, out_sz, "AUTO3");
        else if (raw_val == 0xFFFF || raw_val == 0xFFFFFFFFu || raw_val == 0) snprintf(out, out_sz, "AUTO");
        else if (raw_val & 0x80000000u) snprintf(out, out_sz, "A%u", raw_val & 0x7FFFFFFFu);
        else if (raw_val & 0x40000000u) snprintf(out, out_sz, "%u*", raw_val & 0x3FFFFFFFu);
        else snprintf(out, out_sz, "%u", raw_val);
    } else if (slot == SLOT_WB) {
        const char *lb = wb_label(raw_val);
        if (lb) snprintf(out, out_sz, "%s", lb);
        else if (raw_val >= 1000 && raw_val <= 15000) snprintf(out, out_sz, "%uK", raw_val);
        else snprintf(out, out_sz, "0x%04X", raw_val);
    } else if (slot == SLOT_WB_KELVIN) {
        snprintf(out, out_sz, "%uK", raw_val);
    } else if (slot == SLOT_WB_SHIFT_R) {
        int32_t sv = dtc_is_signed(data_type) ? dtc_to_i32(raw_val, data_type) : (int32_t)(int16_t)(raw_val & 0xFFFFu);
        if (sv == 0) snprintf(out, out_sz, "R0");
        else         snprintf(out, out_sz, "R%+d", (int)sv);
    } else if (slot == SLOT_WB_SHIFT_B) {
        int32_t sv = dtc_is_signed(data_type) ? dtc_to_i32(raw_val, data_type) : (int32_t)(int16_t)(raw_val & 0xFFFFu);
        if (sv == 0) snprintf(out, out_sz, "B0");
        else         snprintf(out, out_sz, "B%+d", (int)sv);
    } else {
        snprintf(out, out_sz, "0x%X", raw_val);
    }
}

int fuji_parse_time_str(const char *s) {
    if (!s || !s[0]) return -1;
    int parts[4];
    int nparts = 0;
    const char *p = s;
    while (*p && nparts < 4) {
        while (*p && !isdigit((unsigned char)*p) && *p != ':') p++;
        if (!isdigit((unsigned char)*p)) break;
        int v = 0;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (*p - '0');
            p++;
        }
        parts[nparts++] = v;
        if (*p == ':') p++;
    }
    if (nparts == 1) return parts[0];
    if (nparts == 2) return parts[0] * 60 + parts[1];
    if (nparts == 3) return parts[0] * 3600 + parts[1] * 60 + parts[2];
    return -1;
}

/* ---- Query & Parse DevicePropDesc (0x1014), full RangeForm + enum + STR ---- */
static int query_one_prop(fuji_cam_t *cam, int slot, uint16_t code, fuji_prop_t *dst) {
    uint32_t p = code;
    uint16_t prc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_DESC, &p, 1, NULL, 0, true, 1200, &prc) != 0) {
        return -1;
    }
    if (prc != PTP_RC_OK || cam->rx_len < 6) {
        return 1;
    }

    const uint8_t *d = cam->rx_buf;
    size_t len = cam->rx_len;
    size_t off = 0;

    uint16_t pcode = rd_u16(d + off); off += 2;
    uint16_t dtc   = rd_u16(d + off); off += 2;
    uint8_t  gset  = d[off++];

    dst->prop_code = pcode;
    dst->data_type = dtc;
    dst->get_set = gset;
    dst->available = false;
    dst->is_string = false;
    dst->is_range = false;
    dst->range_min = 0;
    dst->range_max = 0;
    dst->range_step = 0;
    dst->num_values = 0;
    dst->current_idx = -1;
    dst->current_str[0] = '\0';

    if (dtc == PTP_DTC_STR) {
        char def_s[FUJI_MAX_STR_LEN] = {0};
        char cur_s[FUJI_MAX_STR_LEN] = {0};
        off = rd_ptp_str(d, len, off, def_s, sizeof(def_s));
        off = rd_ptp_str(d, len, off, cur_s, sizeof(cur_s));
        trim_inplace(cur_s);

        dst->available = true;
        dst->is_string = true;
        snprintf(dst->current_str, sizeof(dst->current_str), "%s", cur_s);
        if (slot == SLOT_SHUTTER) {
            fuji_format_shutter_str(cur_s, dst->display, sizeof(dst->display));
        } else {
            snprintf(dst->display, sizeof(dst->display), "%s", cur_s[0] ? cur_s : "--");
        }

        if (off < len) {
            uint8_t form = d[off++];
            if (form == 2 && off + 2 <= len) {
                uint16_t cnt = rd_u16(d + off); off += 2;
                for (uint16_t i = 0; i < cnt && off < len && dst->num_values < FUJI_MAX_PROP_VALUES; i++) {
                    char item[FUJI_MAX_STR_LEN] = {0};
                    off = rd_ptp_str(d, len, off, item, sizeof(item));
                    trim_inplace(item);
                    if (item[0]) {
                        snprintf(dst->str_values[dst->num_values], FUJI_MAX_STR_LEN, "%s", item);
                        dst->num_values++;
                    }
                }
            }
        }
        for (int i = 0; i < dst->num_values; i++) {
            if (strcmp(dst->str_values[i], dst->current_str) == 0) {
                dst->current_idx = i;
                break;
            }
        }
        return 0;
    }

    size_t sz = dtc_size(dtc);
    if (sz == 0 || off + 2 * sz + 1 > len) {
        fuji_log("Prop 0x%04x unsupported dtc=0x%04x len=%zu", code, dtc, len);
        return 1;
    }

    (void)rd_dtc(d, len, dtc, &off);
    uint32_t cur = rd_dtc(d, len, dtc, &off);
    uint8_t form = d[off++];

    dst->available = true;
    dst->current_val = cur;

    if (form == 1 && off + 3 * sz <= len) {
        uint32_t rmin  = rd_dtc(d, len, dtc, &off);
        uint32_t rmax  = rd_dtc(d, len, dtc, &off);
        uint32_t rstep = rd_dtc(d, len, dtc, &off);
        int32_t smin  = dtc_is_signed(dtc) ? dtc_to_i32(rmin, dtc)  : (int32_t)rmin;
        int32_t smax  = dtc_is_signed(dtc) ? dtc_to_i32(rmax, dtc)  : (int32_t)rmax;
        int32_t sstep = dtc_is_signed(dtc) ? dtc_to_i32(rstep, dtc) : (int32_t)rstep;
        if (sstep > 0 && smax >= smin) {
            dst->is_range = true;
            dst->range_min = smin;
            dst->range_max = smax;
            dst->range_step = sstep;
            /* Also populate enum array for small ranges (e.g. Shift R/B -9..+9) */
            for (int32_t v = smin; v <= smax && dst->num_values < FUJI_MAX_PROP_VALUES; v += sstep) {
                dst->values[dst->num_values++] = i32_to_dtc_masked(v, dtc);
                if (smax - v < sstep) break;
            }
        }
    } else if (form == 2 && off + 2 <= len) {
        uint16_t cnt = rd_u16(d + off); off += 2;
        for (uint16_t i = 0; i < cnt && off + sz <= len && dst->num_values < FUJI_MAX_PROP_VALUES; i++) {
            dst->values[dst->num_values++] = rd_dtc(d, len, dtc, &off);
        }
    }

    for (int i = 0; i < dst->num_values; i++) {
        if (dst->values[i] == cur) {
            dst->current_idx = i;
            break;
        }
    }

    fuji_format_prop_value(slot, pcode, dtc, cur, dst->display, sizeof(dst->display));
    return 0;
}

int fuji_query_props(fuji_cam_t *cam) {
    if (!cam->connected) return -1;

    static const uint16_t candidates[SLOT_TOTAL][3] = {
        /* SLOT_APERTURE   */ { 0x5007, 0xD240, 0xD218 },
        /* SLOT_SHUTTER    */ { 0x500D, 0xD241, 0x0000 },
        /* SLOT_ISO        */ { 0x500F, 0xD242, 0xD02B },
        /* SLOT_WB         */ { 0x5005, 0xD26C, 0x0000 },
        /* SLOT_WB_KELVIN  */ { 0xD26F, 0xD017, 0x0000 },
        /* SLOT_WB_SHIFT_R */ { 0xD26D, 0xD00B, 0x0000 },
        /* SLOT_WB_SHIFT_B */ { 0xD26E, 0xD00C, 0x0000 },
    };

    for (int slot = 0; slot < SLOT_TOTAL; slot++) {
        fuji_prop_t *target = slot_ptr(cam, slot);
        if (!target) continue;

        fuji_prop_t best_ro;
        bool have_ro = false;
        bool found_rw = false;
        memset(&best_ro, 0, sizeof(best_ro));

        for (int c = 0; c < 3; c++) {
            uint16_t code = candidates[slot][c];
            if (code == 0) continue;
            fuji_prop_t tmp = *target;
            tmp.available = false;
            int r = query_one_prop(cam, slot, code, &tmp);
            if (r == -1) return -1;
            if (r != 0 || !tmp.available) continue;

            if (tmp.is_range) {
                fuji_log("Prop %-8s 0x%04x dtc=0x%04x gs=%u cur='%s' range=[%d..%d step %d]",
                         tmp.long_label, tmp.prop_code, tmp.data_type, tmp.get_set,
                         tmp.display, tmp.range_min, tmp.range_max, tmp.range_step);
            } else {
                fuji_log("Prop %-8s 0x%04x dtc=0x%04x gs=%u cur='%s' (raw=0x%x/'%s') nvals=%d",
                         tmp.long_label, tmp.prop_code, tmp.data_type, tmp.get_set,
                         tmp.display, tmp.current_val,
                         tmp.is_string ? tmp.current_str : "-", tmp.num_values);
            }

            if (tmp.get_set == 1 && (tmp.num_values > 1 || (tmp.is_range && tmp.range_max > tmp.range_min))) {
                *target = tmp;
                found_rw = true;
                break;
            }
            if (!have_ro) {
                best_ro = tmp;
                have_ro = true;
            }
        }

        if (!found_rw && have_ro) {
            *target = best_ro;
        }
    }
    return 0;
}

/* ---- Ultra-fast live 2-way poll via GetDevicePropValue (0x1015) ---- */
int fuji_poll_one_prop(fuji_cam_t *cam, int slot) {
    if (!cam->connected) return 0;
    fuji_prop_t *pr = slot_ptr(cam, slot);
    if (!pr || !pr->available || pr->prop_code == 0) return 0;

    uint32_t p = pr->prop_code;
    uint16_t grc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_VALUE, &p, 1, NULL, 0, true, 400, &grc) != 0) {
        return -1;
    }
    if (grc != PTP_RC_OK) return 0;

    if (pr->is_string) {
        if (cam->rx_len < 2) return 0;
        char real_s[FUJI_MAX_STR_LEN] = {0};
        rd_ptp_str(cam->rx_buf, cam->rx_len, 0, real_s, sizeof(real_s));
        trim_inplace(real_s);
        if (real_s[0] && strcmp(real_s, pr->current_str) != 0) {
            snprintf(pr->current_str, sizeof(pr->current_str), "%s", real_s);
            if (slot == SLOT_SHUTTER) {
                fuji_format_shutter_str(real_s, pr->display, sizeof(pr->display));
            } else {
                snprintf(pr->display, sizeof(pr->display), "%s", real_s);
            }
            pr->current_idx = -1;
            for (int i = 0; i < pr->num_values; i++) {
                if (strcmp(pr->str_values[i], real_s) == 0) { pr->current_idx = i; break; }
            }
            return 1;
        }
        return 0;
    }

    size_t sz = dtc_size(pr->data_type);
    if (sz == 0 || cam->rx_len < sz) return 0;
    size_t o = 0;
    uint32_t real_v = rd_dtc(cam->rx_buf, cam->rx_len, pr->data_type, &o);
    if (real_v != pr->current_val) {
        pr->current_val = real_v;
        fuji_format_prop_value(slot, pr->prop_code, pr->data_type, real_v,
                               pr->display, sizeof(pr->display));
        if (slot == SLOT_WB_SHIFT_R || slot == SLOT_WB_SHIFT_B) {
            fuji_log("Polled %s (0x%04x) changed on camera -> '%s' (0x%x)",
                     pr->long_label, pr->prop_code, pr->display, real_v);
        }
        pr->current_idx = -1;
        for (int i = 0; i < pr->num_values; i++) {
            if (pr->values[i] == real_v) { pr->current_idx = i; break; }
        }
        return 1;
    }
    return 0;
}

static int read_rec_time_prop(fuji_cam_t *cam, uint16_t code, int *out_sec,
                              char *raw_out, size_t raw_sz) {
    uint32_t p = code;
    uint16_t grc = 0;
    if (ptp_tx(cam, PTP_OC_GET_DEV_PROP_VALUE, &p, 1, NULL, 0, true, 350, &grc) != 0) {
        return -1;
    }
    if (grc != PTP_RC_OK || cam->rx_len == 0) {
        if (raw_out && raw_sz) raw_out[0] = '\0';
        return 1;
    }

    if (cam->rx_len >= 3 && (size_t)(1 + cam->rx_buf[0] * 2u) == cam->rx_len) {
        char s[32] = {0};
        rd_ptp_str(cam->rx_buf, cam->rx_len, 0, s, sizeof(s));
        trim_inplace(s);
        if (raw_out && raw_sz) snprintf(raw_out, raw_sz, "%s", s);
        int sec = fuji_parse_time_str(s);
        if (sec >= 0) {
            *out_sec = sec;
            return 0;
        }
        return 1;
    }

    if (cam->rx_len == 4) {
        int sec = (int)rd_u32(cam->rx_buf);
        if (raw_out && raw_sz) snprintf(raw_out, raw_sz, "u32:%d", sec);
        if (sec >= 0 && sec < 864000) {
            *out_sec = sec;
            return 0;
        }
    } else if (cam->rx_len == 2) {
        int sec = (int)rd_u16(cam->rx_buf);
        if (raw_out && raw_sz) snprintf(raw_out, raw_sz, "u16:%d", sec);
        *out_sec = sec;
        return 0;
    }

    if (raw_out && raw_sz) snprintf(raw_out, raw_sz, "len=%zu", cam->rx_len);
    return 1;
}

int fuji_poll_rec_state(fuji_cam_t *cam) {
    if (!cam->connected) return 0;

    uint32_t now = now_ms();
    /* X-S20 takes ~3.6-4.0s after D208=0x0804 before 0xD284 ticks 0->1: keep 5.5s grace! */
    bool in_grace = (cam->rec_last_cmd_ms != 0 && (now - cam->rec_last_cmd_ms) < 5500u);
    bool changed = false;

    int rem = -1, el = -1;
    char rem_s[32] = {0}, el_s[32] = {0};

    /* Poll 0xD284 (elapsed) first; once confirmed working, skip 0xD285 to cut REC poll traffic by 50%! */
    int re = read_rec_time_prop(cam, FUJI_PC_MOVIE_ELAPSED_SEC, &el, el_s, sizeof(el_s));
    if (re == -1) return -1;

    int rr = 1;
    if (!cam->rec_have_el || re != 0 || cam->rec_diag_logs < 1) {
        rr = read_rec_time_prop(cam, FUJI_PC_MOVIE_REMAIN_SEC, &rem, rem_s, sizeof(rem_s));
        if (rr == -1) return -1;
    }

    if (cam->rec_diag_logs < 3) {
        fuji_log("REC poll diag: D284(el)=%d('%s',rc=%d) D285(rem)=%d('%s',rc=%d)",
                 el, el_s, re, rem, rem_s, rr);
        cam->rec_diag_logs++;
    }

    if (re == 0 || rr == 0) cam->rec_props_seen = true;

    if (re == 0) {
        if (cam->rec_have_el) {
            if (el > cam->rec_prev_el) {
                cam->rec_last_tick_ms = now;
                if (!cam->recording && !in_grace) {
                    cam->recording = true;
                    cam->rec_start_ms = now - (uint32_t)(el * 1000);
                    changed = true;
                    fuji_log("CAM REC -> ON via 0xD284 elapsed %d -> %d ('%s')",
                             cam->rec_prev_el, el, el_s);
                }
            } else if (cam->recording && !in_grace &&
                       (el < cam->rec_prev_el ||
                        (cam->rec_last_tick_ms != 0 && (now - cam->rec_last_tick_ms) > 3200u))) {
                cam->recording = false;
                changed = true;
                fuji_log("CAM REC -> OFF (0xD284 %d -> %d, idle %u ms)",
                         cam->rec_prev_el, el,
                         cam->rec_last_tick_ms ? (now - cam->rec_last_tick_ms) : 0u);
            }
        }
        cam->rec_prev_el = el;
        cam->rec_have_el = true;
    }

    if (rr == 0) {
        if (cam->rec_have_rem) {
            if (rem < cam->rec_prev_rem) {
                bool second_drop = (cam->rec_last_tick_ms != 0 && (now - cam->rec_last_tick_ms) < 2500u);
                cam->rec_last_tick_ms = now;
                if (!cam->recording && !in_grace && second_drop) {
                    cam->recording = true;
                    cam->rec_start_ms = now - 500u;
                    changed = true;
                    fuji_log("CAM REC -> ON via 0xD285 remain %d -> %d ('%s')",
                             cam->rec_prev_rem, rem, rem_s);
                }
            } else if (re != 0 && cam->recording && !in_grace &&
                       cam->rec_last_tick_ms != 0 &&
                       (now - cam->rec_last_tick_ms) > 3200u) {
                cam->recording = false;
                changed = true;
                fuji_log("CAM REC -> OFF (0xD285 steady at %d, idle %u ms)",
                         rem, now - cam->rec_last_tick_ms);
            }
        }
        cam->rec_prev_rem = rem;
        cam->rec_have_rem = true;
    }

    return changed ? 1 : 0;
}

int fuji_refresh_kelvin(fuji_cam_t *cam) {
    if (!cam->connected) return -1;
    static const uint16_t k_codes[2] = { 0xD26F, 0xD017 };
    for (int i = 0; i < 2; i++) {
        fuji_prop_t tmp = cam->wb_props[WB_EXTRA_KELVIN];
        tmp.available = false;
        int r = query_one_prop(cam, SLOT_WB_KELVIN, k_codes[i], &tmp);
        if (r == -1) return -1;
        if (r == 0 && tmp.available && (tmp.current_val > 0 || tmp.is_range)) {
            cam->wb_props[WB_EXTRA_KELVIN] = tmp;
            fuji_log("Refreshed KELVIN 0x%04x cur='%s' range=[%d..%d step %d]",
                     tmp.prop_code, tmp.display, tmp.range_min, tmp.range_max, tmp.range_step);
            return 0;
        }
    }
    return 1;
}

static void ensure_wb_kelvin_mode(fuji_cam_t *cam) {
    fuji_prop_t *wb = &cam->props[PROP_WB];
    if (!wb->available || wb->current_val == FUJI_WB_MODE_KELVIN) return;

    int k_idx = -1;
    for (int i = 0; i < wb->num_values; i++) {
        if (wb->values[i] == FUJI_WB_MODE_KELVIN) { k_idx = i; break; }
    }
    if (k_idx < 0) return;

    uint16_t prc = 0;
    if (ptp_set_prop_dtc(cam, wb->prop_code, wb->data_type, FUJI_WB_MODE_KELVIN, &prc) == 0 &&
        prc == PTP_RC_OK) {
        wb->current_val = FUJI_WB_MODE_KELVIN;
        wb->current_idx = k_idx;
        snprintf(wb->display, sizeof(wb->display), "K");
        fuji_log("Auto-switched WB Mode -> K (0x8007) before Kelvin adjust");
        fuji_refresh_kelvin(cam);
    } else {
        fuji_log("Auto-switch WB Mode -> K failed prc=0x%04x", prc);
    }
}

/* ---- Write numeric property value directly (handles signed & full RangeForm!) ---- */
static int write_prop_i32(fuji_cam_t *cam, int slot, int32_t target_i32, char *msg, size_t msg_sz) {
    fuji_prop_t *pr = slot_ptr(cam, slot);
    if (!pr || !pr->available) return 1;

    uint32_t new_val = i32_to_dtc_masked(target_i32, pr->data_type);
    uint16_t prc = 0;
    int rc = ptp_set_prop_dtc(cam, pr->prop_code, pr->data_type, new_val, &prc);

    char new_str[32];
    fuji_format_prop_value(slot, pr->prop_code, pr->data_type, new_val, new_str, sizeof(new_str));
    fuji_log("Set %s (0x%04x) -> %d (0x%x '%s') rc=%d prc=0x%04x",
             pr->long_label, pr->prop_code, (int)target_i32, new_val, new_str, rc, prc);

    if (rc != 0) return -1;
    if (prc == PTP_RC_OK) {
        pr->current_val = new_val;
        pr->current_idx = -1;
        for (int i = 0; i < pr->num_values; i++) {
            if (pr->values[i] == new_val) { pr->current_idx = i; break; }
        }
        snprintf(pr->display, sizeof(pr->display), "%s", new_str);
        if (msg) snprintf(msg, msg_sz, "%s: %s", pr->long_label, pr->display);
        return 0;
    }
    if (msg) snprintf(msg, msg_sz, "%s ERR 0x%04X", pr->long_label, prc);
    return 1;
}

int fuji_reset_wb_shift(fuji_cam_t *cam, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    int r1 = write_prop_i32(cam, SLOT_WB_SHIFT_R, 0, NULL, 0);
    if (r1 == -1) return -1;
    int r2 = write_prop_i32(cam, SLOT_WB_SHIFT_B, 0, NULL, 0);
    if (r2 == -1) return -1;
    if (msg) snprintf(msg, msg_sz, "WB SHIFT RESET: R0 B0");
    return (r1 == 0 && r2 == 0) ? 0 : 1;
}

int fuji_set_wb_shift_pair(fuji_cam_t *cam, int32_t target_r, int32_t target_b,
                           char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    if (target_r < -9) target_r = -9;
    if (target_r > 9)  target_r = 9;
    if (target_b < -9) target_b = -9;
    if (target_b > 9)  target_b = 9;

    int32_t cur_r = fuji_prop_signed_val(&cam->wb_props[WB_EXTRA_SHIFT_R]);
    int32_t cur_b = fuji_prop_signed_val(&cam->wb_props[WB_EXTRA_SHIFT_B]);
    int r1 = 0, r2 = 0;

    if (target_r != cur_r && cam->wb_props[WB_EXTRA_SHIFT_R].available) {
        r1 = write_prop_i32(cam, SLOT_WB_SHIFT_R, target_r, NULL, 0);
        if (r1 == -1) return -1;
    }
    if (target_b != cur_b && cam->wb_props[WB_EXTRA_SHIFT_B].available) {
        r2 = write_prop_i32(cam, SLOT_WB_SHIFT_B, target_b, NULL, 0);
        if (r2 == -1) return -1;
    }
    if (msg) snprintf(msg, msg_sz, "WB SHIFT: R%+d B%+d", (int)target_r, (int)target_b);
    return (r1 == 0 && r2 == 0) ? 0 : 1;
}

/* ---- Step Property (+1 / -1) with unconditional 100K Kelvin steps & 0x2019 retry ---- */
int fuji_step_prop(fuji_cam_t *cam, int slot, int delta, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    fuji_prop_t *pr = slot_ptr(cam, slot);
    if (!pr) return -1;

    if (!pr->available) {
        if (msg) snprintf(msg, msg_sz, "%s N/A", pr->long_label);
        return 1;
    }

    if (slot == SLOT_WB_KELVIN) {
        ensure_wb_kelvin_mode(cam);
        if (pr->current_val == 0) {
            fuji_refresh_kelvin(cam);
        }
        int32_t kmin = (pr->is_range && pr->range_min >= 1000) ? pr->range_min : 2500;
        int32_t kmax = (pr->is_range && pr->range_max >= kmin) ? pr->range_max : 10000;
        int32_t cur = (int32_t)pr->current_val;
        if (cur < kmin) cur = kmin;
        if (cur > kmax) cur = kmax;

        /* Strictly step by 100K (e.g. 2500 -> 2600 -> 2700), even if camera reports 10K enum!
         * Fujifilm X-S20 firmware resets 0xD26D/0xD26E to 0 when 0xD26F is written,
         * so snapshot & immediately restore user's WB Shift right after writing Kelvin! */
        int32_t saved_r = fuji_prop_signed_val(&cam->wb_props[WB_EXTRA_SHIFT_R]);
        int32_t saved_b = fuji_prop_signed_val(&cam->wb_props[WB_EXTRA_SHIFT_B]);

        int32_t next;
        if (delta > 0) next = ((cur / 100) + 1) * 100;
        else           next = ((cur % 100) != 0) ? (cur / 100) * 100 : (cur - 100);
        if (next < kmin) next = kmin;
        if (next > kmax) next = kmax;
        if (next == cur) {
            if (msg) snprintf(msg, msg_sz, "KELVIN LIMIT (%s)", pr->display);
            return 0;
        }
        int wr = write_prop_i32(cam, slot, next, msg, msg_sz);
        if (wr == 0 && (saved_r != 0 || saved_b != 0)) {
            if (saved_r != 0 && cam->wb_props[WB_EXTRA_SHIFT_R].available) {
                (void)write_prop_i32(cam, SLOT_WB_SHIFT_R, saved_r, NULL, 0);
            }
            if (saved_b != 0 && cam->wb_props[WB_EXTRA_SHIFT_B].available) {
                (void)write_prop_i32(cam, SLOT_WB_SHIFT_B, saved_b, NULL, 0);
            }
            fuji_log("Preserved WB Shift after Kelvin change: R%+d B%+d", (int)saved_r, (int)saved_b);
        }
        return wr;
    }

    /* Fast direct signed stepping for WB Shift R / B when RangeForm is active */
    if ((slot == SLOT_WB_SHIFT_R || slot == SLOT_WB_SHIFT_B) &&
        pr->is_range && pr->range_max > pr->range_min) {
        int32_t cur = fuji_prop_signed_val(pr);
        int32_t next = cur + delta * (pr->range_step > 0 ? pr->range_step : 1);
        if (next < pr->range_min) next = pr->range_min;
        if (next > pr->range_max) next = pr->range_max;
        if (next == cur) {
            if (msg) snprintf(msg, msg_sz, "%s LIMIT (%s)", pr->long_label, pr->display);
            return 0;
        }
        return write_prop_i32(cam, slot, next, msg, msg_sz);
    }

    if (pr->num_values <= 1) {
        if (msg) snprintf(msg, msg_sz, "%s FIXED (%s)", pr->long_label, pr->display);
        return 1;
    }

    int idx = pr->current_idx;
    if (idx < 0) idx = 0;
    int next = idx + delta;
    if (next < 0) next = 0;
    if (next >= pr->num_values) next = pr->num_values - 1;
    if (next == idx && pr->current_idx >= 0) {
        if (msg) snprintf(msg, msg_sz, "%s LIMIT (%s)", pr->long_label, pr->display);
        return 0;
    }

    if (pr->is_string) {
        char new_s[FUJI_MAX_STR_LEN];
        snprintf(new_s, sizeof(new_s), "%s", pr->str_values[next]);
        uint8_t sbuf[128];
        size_t slen = wr_ptp_str(new_s, sbuf, sizeof(sbuf));
        if (slen == 0) return -1;
        uint16_t prc = 0;
        int rc = ptp_set_prop_bytes(cam, pr->prop_code, sbuf, slen, &prc);
        if (rc == 0 && prc == PTP_RC_DEVICE_BUSY) {
            usleep(45000);
            rc = ptp_set_prop_bytes(cam, pr->prop_code, sbuf, slen, &prc);
        }
        char nice_s[32];
        if (slot == SLOT_SHUTTER) fuji_format_shutter_str(new_s, nice_s, sizeof(nice_s));
        else snprintf(nice_s, sizeof(nice_s), "%s", new_s);
        fuji_log("Set %s (0x%04x STR) -> '%s' ('%s') rc=%d prc=0x%04x",
                 pr->long_label, pr->prop_code, new_s, nice_s, rc, prc);
        if (rc != 0) return -1;
        if (prc == PTP_RC_OK) {
            snprintf(pr->current_str, sizeof(pr->current_str), "%s", new_s);
            snprintf(pr->display, sizeof(pr->display), "%s", nice_s);
            pr->current_idx = next;
            if (msg) snprintf(msg, msg_sz, "%s: %s", pr->long_label, pr->display);
            return 0;
        }
        if (msg) snprintf(msg, msg_sz, "%s ERR 0x%04X", pr->long_label, prc);
        return 1;
    }

    int32_t target = dtc_is_signed(pr->data_type) ? dtc_to_i32(pr->values[next], pr->data_type)
                                                  : (int32_t)pr->values[next];
    int wr = write_prop_i32(cam, slot, target, msg, msg_sz);
    /* When switching WB Mode into K (0x8007), immediately re-query Kelvin (0xD26F)! */
    if (wr == 0 && slot == SLOT_WB && (uint32_t)target == FUJI_WB_MODE_KELVIN) {
        fuji_refresh_kelvin(cam);
    }
    return wr;
}

/* ---- Movie REC Start / Stop ---- */
static int send_d208_and_100e(fuji_cam_t *cam, uint16_t d208_val, uint16_t *rc_100e) {
    uint16_t prc = 0;
    if (ptp_set_prop_u16(cam, FUJI_PC_MOVIE_REC, d208_val, &prc) != 0) return -1;
    fuji_log("D208 (u16=0x%04x) -> 0x%04x", d208_val, prc);
    if (prc != PTP_RC_OK) {
        if (ptp_set_prop_u32(cam, FUJI_PC_MOVIE_REC, d208_val, &prc) != 0) return -1;
        fuji_log("D208 (u32=0x%04x) -> 0x%04x", d208_val, prc);
        if (prc != PTP_RC_OK) {
            *rc_100e = prc;
            return 1;
        }
    }
    uint32_t params[2] = { 0, 0 };
    if (ptp_tx(cam, PTP_OC_INITIATE_CAPTURE, params, 2, NULL, 0, false, 1500, rc_100e) != 0) {
        return -1;
    }
    fuji_log("D208=0x%04x + InitiateCapture(0x100E) -> 0x%04x", d208_val, *rc_100e);
    return (*rc_100e == PTP_RC_OK) ? 0 : 1;
}

int fuji_toggle_rec(fuji_cam_t *cam, char *msg, size_t msg_sz) {
    if (!cam->connected) return -1;
    uint16_t prc = 0;
    uint32_t now = now_ms();

    if (!cam->recording) {
        int r = send_d208_and_100e(cam, 0x0804, &prc);
        if (r == -1) return -1;
        if (r != 0) {
            r = send_d208_and_100e(cam, 0x0800, &prc);
            if (r == -1) return -1;
        }
        if (r != 0 && fuji_has_op(cam, FUJI_OC_REC_START)) {
            uint32_t p = 0;
            if (ptp_tx(cam, FUJI_OC_REC_START, &p, 1, NULL, 0, false, 1500, &prc) == 0) {
                fuji_log("REC 0x9020(0) -> 0x%04x", prc);
                r = (prc == PTP_RC_OK) ? 0 : 1;
            }
        }
        if (r == 0) {
            cam->recording = true;
            cam->rec_start_ms = now;
            cam->rec_last_cmd_ms = now;
            cam->rec_last_tick_ms = now;
            cam->lv_empty_streak = 0;
            if (msg) snprintf(msg, msg_sz, "REC STARTED");
            return 0;
        }
        if (msg) snprintf(msg, msg_sz, "REC ERR 0x%04X (MOVIE mode?)", prc);
        return 1;
    } else {
        int r = send_d208_and_100e(cam, 0x0080, &prc);
        if (r == -1) return -1;
        if (r != 0 && fuji_has_op(cam, FUJI_OC_REC_STOP)) {
            uint32_t p = 0;
            if (ptp_tx(cam, FUJI_OC_REC_STOP, &p, 1, NULL, 0, false, 1500, &prc) == 0) {
                fuji_log("STOP 0x9021(0) -> 0x%04x", prc);
                r = (prc == PTP_RC_OK) ? 0 : 1;
            }
        }
        cam->recording = false;
        cam->rec_last_cmd_ms = now;
        cam->lv_empty_streak = 0;
        if (r == 0) {
            if (msg) snprintf(msg, msg_sz, "REC STOPPED");
            return 0;
        }
        if (msg) snprintf(msg, msg_sz, "STOP ERR 0x%04X", prc);
        return 1;
    }
}
