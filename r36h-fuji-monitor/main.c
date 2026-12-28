#define _GNU_SOURCE
#include <SDL.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "font8x8.h"
#include "ptp_fuji.h"

#define SCREEN_W 640
#define SCREEN_H 480
#define LOG_PATH "/home/ark/fuji_monitor.log"
#define GCDB_PATH "/opt/system/Tools/PortMaster/gamecontrollerdb.txt"

#define BAR_H       48
#define CARD_H      30
#define LEGEND_Y    (SCREEN_H - 11)

/* ---- Dynamic SDL2_image loader ---- */
typedef SDL_Surface *(*img_load_jpg_rw_fn)(SDL_RWops *src);
typedef SDL_Surface *(*img_load_rw_fn)(SDL_RWops *src, int freesrc);

static void *g_img_so = NULL;
static img_load_jpg_rw_fn g_img_load_jpg = NULL;
static img_load_rw_fn g_img_load_rw = NULL;

static int load_sdl_image(void) {
    g_img_so = dlopen("libSDL2_image-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!g_img_so) {
        g_img_so = dlopen("/lib/aarch64-linux-gnu/libSDL2_image-2.0.so.0", RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_img_so) return -1;
    *(void **)(&g_img_load_jpg) = dlsym(g_img_so, "IMG_LoadJPG_RW");
    *(void **)(&g_img_load_rw)  = dlsym(g_img_so, "IMG_Load_RW");
    return (g_img_load_jpg || g_img_load_rw) ? 0 : -1;
}

static SDL_AudioDeviceID g_audio_dev = 0;
static int16_t *g_sfx_start = NULL;
static Uint32   g_sfx_start_bytes = 0;
static int16_t *g_sfx_stop = NULL;
static Uint32   g_sfx_stop_bytes = 0;

static int16_t *synth_two_tone(int f1, int ms1, int f2, int ms2, float amp, Uint32 *out_bytes) {
    const int sr = 22050;
    int n1 = (sr * ms1) / 1000;
    int n2 = (sr * ms2) / 1000;
    int total = n1 + n2;
    int16_t *buf = (int16_t *)malloc((size_t)total * sizeof(int16_t));
    if (!buf) { *out_bytes = 0; return NULL; }
    const float two_pi = 6.2831853f;
    float phase = 0.0f;
    for (int i = 0; i < total; i++) {
        int local_i = (i < n1) ? i : (i - n1);
        int local_n = (i < n1) ? n1 : n2;
        float freq = (i < n1) ? (float)f1 : (float)f2;
        float env = 1.0f;
        int fade_in = sr / 250;
        int fade_out = sr / 45;
        if (local_i < fade_in) env = (float)local_i / (float)fade_in;
        else if (local_i > local_n - fade_out) env = (float)(local_n - local_i) / (float)fade_out;
        if (env < 0.0f) env = 0.0f;
        buf[i] = (int16_t)(sinf(phase) * env * amp * 32767.0f);
        phase += two_pi * freq / (float)sr;
    }
    *out_bytes = (Uint32)((size_t)total * sizeof(int16_t));
    return buf;
}

static void init_rec_audio(void) {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fuji_log("Audio init skipped: %s", SDL_GetError());
        return;
    }
    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = 22050;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    g_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!g_audio_dev) {
        fuji_log("SDL_OpenAudioDevice failed: %s", SDL_GetError());
        return;
    }
    g_sfx_start = synth_two_tone(1046, 55, 1568, 95, 0.30f, &g_sfx_start_bytes);
    g_sfx_stop  = synth_two_tone(1318, 55, 880,  95, 0.28f, &g_sfx_stop_bytes);
    SDL_PauseAudioDevice(g_audio_dev, 0);
    fuji_log("REC audio chimes ready (dev=%u, %dHz)", g_audio_dev, have.freq);
}

static void play_rec_chime(bool is_start) {
    if (!g_audio_dev) return;
    SDL_ClearQueuedAudio(g_audio_dev);
    if (is_start && g_sfx_start && g_sfx_start_bytes > 0) {
        SDL_QueueAudio(g_audio_dev, g_sfx_start, g_sfx_start_bytes);
    } else if (!is_start && g_sfx_stop && g_sfx_stop_bytes > 0) {
        SDL_QueueAudio(g_audio_dev, g_sfx_stop, g_sfx_stop_bytes);
    }
}

static void shutdown_rec_audio(void) {
    if (g_audio_dev) {
        SDL_CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
    }
    free(g_sfx_start); g_sfx_start = NULL;
    free(g_sfx_stop);  g_sfx_stop = NULL;
}

/* ---- Shared State ---- */
enum {
    CMD_NONE = 0,
    CMD_STEP_PROP,
    CMD_TOGGLE_REC,
    CMD_REFRESH_PROPS,
    CMD_TOGGLE_LV_QUAL,
    CMD_RESET_WB_SHIFT,
    CMD_REFRESH_KELVIN,
    CMD_SET_WB_SHIFT,
    CMD_SET_LV_MODE
};

typedef struct {
    int type;
    int slot;
    int delta;
} user_cmd_t;

#define CMD_Q_SIZE 16

typedef struct {
    pthread_mutex_t mu;
    bool quit;

    uint8_t *rgb_buf;
    size_t   rgb_cap;
    int      frame_w;
    int      frame_h;
    uint32_t frame_seq;

    bool     connected;
    bool     recording;
    bool     rec_pending;
    bool     rec_pending_target;
    uint32_t rec_start_ms;
    uint32_t lv_qual_val;
    int      cam_bat_pct;
    float    fps;
    int      last_kb;
    int      last_fetch_ms;
    int      last_decode_ms;
    char     status[160];
    char     toast[96];
    uint32_t toast_until_ms;
    fuji_prop_t props[PROP_COUNT];
    fuji_prop_t wb_props[WB_EXTRA_COUNT];

    bool     peaking_on;
    bool     wb_menu_open;
    int      lv_mode;      /* 0=FULL (24fps), 1=ECO (12fps, lighter on cam), 2=PAUSED (100% cam ctrl!) */
    int      sharp_mode;   /* 0=OFF, 1=LOW (clean crisp), 2=HIGH (strong focus edge) */
    int      sound_event;  /* 0=none, 1=rec start chime, 2=rec stop chime */

    user_cmd_t cmd_q[CMD_Q_SIZE];
    int cmd_head;
    int cmd_tail;
} shared_t;

static shared_t g_sh;
static volatile sig_atomic_t g_sig_quit = 0;

static void on_sig(int s) { (void)s; g_sig_quit = 1; }

static uint32_t ticks_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void init_shared_prop_labels(void) {
    static const char *const s_lbl[PROP_COUNT] = { "F", "SS", "ISO", "WB" };
    static const char *const l_lbl[PROP_COUNT] = { "APERTURE", "SHUTTER", "ISO", "WB" };
    for (int i = 0; i < PROP_COUNT; i++) {
        g_sh.props[i].label = s_lbl[i];
        g_sh.props[i].long_label = l_lbl[i];
        g_sh.props[i].current_idx = -1;
        snprintf(g_sh.props[i].display, sizeof(g_sh.props[i].display), "--");
    }
    static const char *const ws_lbl[WB_EXTRA_COUNT] = { "K", "R", "B" };
    static const char *const wl_lbl[WB_EXTRA_COUNT] = { "KELVIN", "SHIFT R", "SHIFT B" };
    for (int i = 0; i < WB_EXTRA_COUNT; i++) {
        g_sh.wb_props[i].label = ws_lbl[i];
        g_sh.wb_props[i].long_label = wl_lbl[i];
        g_sh.wb_props[i].current_idx = -1;
        snprintf(g_sh.wb_props[i].display, sizeof(g_sh.wb_props[i].display), "--");
    }
    g_sh.cam_bat_pct = -1;
}

static bool has_pending_cmd(void) {
    pthread_mutex_lock(&g_sh.mu);
    bool has = (g_sh.cmd_head != g_sh.cmd_tail);
    pthread_mutex_unlock(&g_sh.mu);
    return has;
}

static void push_cmd(int type, int slot, int delta) {
    pthread_mutex_lock(&g_sh.mu);
    if (type == CMD_TOGGLE_REC && g_sh.connected) {
        g_sh.rec_pending = true;
        g_sh.rec_pending_target = !g_sh.recording;
    }
    int next = (g_sh.cmd_tail + 1) % CMD_Q_SIZE;
    if (next != g_sh.cmd_head) {
        g_sh.cmd_q[g_sh.cmd_tail].type = type;
        g_sh.cmd_q[g_sh.cmd_tail].slot = slot;
        g_sh.cmd_q[g_sh.cmd_tail].delta = delta;
        g_sh.cmd_tail = next;
    }
    pthread_mutex_unlock(&g_sh.mu);
}

static bool pop_cmd(user_cmd_t *out) {
    bool ok = false;
    pthread_mutex_lock(&g_sh.mu);
    if (g_sh.cmd_head != g_sh.cmd_tail) {
        *out = g_sh.cmd_q[g_sh.cmd_head];
        g_sh.cmd_head = (g_sh.cmd_head + 1) % CMD_Q_SIZE;
        ok = true;
    }
    pthread_mutex_unlock(&g_sh.mu);
    return ok;
}

static void set_toast(const char *txt, uint32_t dur_ms) {
    pthread_mutex_lock(&g_sh.mu);
    snprintf(g_sh.toast, sizeof(g_sh.toast), "%s", txt);
    g_sh.toast_until_ms = ticks_ms() + dur_ms;
    pthread_mutex_unlock(&g_sh.mu);
}

static int read_battery_pct(void) {
    /* Prefer dArkOSen BatteryPlus calibrated reading (matches EmulationStation home screen!) */
    FILE *f = fopen("/tmp/battery.percent", "r");
    if (f) {
        int pct = -1;
        if (fscanf(f, "%d", &pct) == 1 && pct >= 0 && pct <= 100) {
            fclose(f);
            return pct;
        }
        fclose(f);
    }
    f = fopen("/sys/class/power_supply/battery/capacity", "r");
    if (!f) return -1;
    int pct = -1;
    if (fscanf(f, "%d", &pct) != 1) pct = -1;
    fclose(f);
    return pct;
}

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

/* Reusable line buffers for zero-malloc fast sharpen pass on Cortex-A35 */
static void apply_sharpen_rgb24(uint8_t *rgb, int w, int h, int mode) {
    if (mode <= 0 || w < 4 || h < 4) return;
    static uint8_t *s_prev = NULL;
    static uint8_t *s_curr = NULL;
    static size_t   s_cap  = 0;

    size_t stride = (size_t)w * 3u;
    if (stride > s_cap) {
        uint8_t *p1 = (uint8_t *)realloc(s_prev, stride);
        uint8_t *p2 = (uint8_t *)realloc(s_curr, stride);
        if (!p1 || !p2) {
            if (p1) s_prev = p1;
            if (p2) s_curr = p2;
            return;
        }
        s_prev = p1;
        s_curr = p2;
        s_cap = stride;
    }

    int shift = (mode == 1) ? 2 : 1; /* LOW: +25%, HIGH: +50% */
    memcpy(s_prev, rgb, stride);
    for (int y = 1; y < h - 1; y++) {
        uint8_t *dst  = rgb + (size_t)y * stride;
        uint8_t *next = dst + stride;
        memcpy(s_curr, dst, stride);
        const uint8_t *cp = s_curr;
        const uint8_t *pp = s_prev;
        const uint8_t *np = next;
        for (size_t x = 3; x < stride - 3; x++) {
            int c = cp[x];
            int lap = (c << 2) - cp[x - 3] - cp[x + 3] - pp[x] - np[x];
            if ((unsigned)(lap + 12) > 24u) {
                dst[x] = clamp_u8(c + (lap >> shift));
            }
        }
        uint8_t *tmp = s_prev;
        s_prev = s_curr;
        s_curr = tmp;
    }
}

static void apply_peaking_rgb24(uint8_t *rgb, int w, int h) {
    if (w < 4 || h < 4) return;
    int stride = w * 3;
    const int thr = 70;
    for (int y = 1; y < h - 1; y++) {
        uint8_t *row = rgb + y * stride;
        uint8_t *row_d = rgb + (y + 1) * stride;
        for (int x = 1; x < w - 1; x++) {
            uint8_t *p = row + x * 3;
            uint8_t *pr = p + 3;
            uint8_t *pd = row_d + x * 3;
            int l0 = (p[0] * 2 + p[1] * 5 + p[2]) >> 3;
            int lr = (pr[0] * 2 + pr[1] * 5 + pr[2]) >> 3;
            int ld = (pd[0] * 2 + pd[1] * 5 + pd[2]) >> 3;
            if (abs(lr - l0) + abs(ld - l0) > thr) {
                p[0] = 255; p[1] = 40; p[2] = 40;
            }
        }
    }
}

static void sync_cam_snapshot(const fuji_cam_t *cam) {
    pthread_mutex_lock(&g_sh.mu);
    g_sh.connected = cam->connected;
    g_sh.recording = cam->recording;
    g_sh.rec_start_ms = cam->rec_start_ms;
    g_sh.lv_qual_val = cam->lv_qual_val;
    g_sh.cam_bat_pct = cam->cam_bat_pct;
    memcpy(g_sh.props, cam->props, sizeof(cam->props));
    memcpy(g_sh.wb_props, cam->wb_props, sizeof(cam->wb_props));
    if (!cam->connected && cam->last_error[0]) {
        snprintf(g_sh.status, sizeof(g_sh.status), "%s", cam->last_error);
    } else if (cam->connected) {
        snprintf(g_sh.status, sizeof(g_sh.status), "FUJI CONNECTED (04cb:%04x)", cam->usb_pid);
    }
    pthread_mutex_unlock(&g_sh.mu);
}

static void process_pending_cmds(fuji_cam_t *cam) {
    user_cmd_t cmd;
    while (pop_cmd(&cmd) && cam->connected) {
        char msg[96] = {0};
        int r = 0;
        if (cmd.type == CMD_STEP_PROP) {
            r = fuji_step_prop(cam, cmd.slot, cmd.delta, msg, sizeof(msg));
        } else if (cmd.type == CMD_RESET_WB_SHIFT) {
            r = fuji_reset_wb_shift(cam, msg, sizeof(msg));
        } else if (cmd.type == CMD_SET_WB_SHIFT) {
            r = fuji_set_wb_shift_pair(cam, cmd.slot, cmd.delta, msg, sizeof(msg));
        } else if (cmd.type == CMD_REFRESH_KELVIN) {
            r = fuji_refresh_kelvin(cam);
            if (r == 0) {
                snprintf(msg, sizeof(msg), "KELVIN: %s", cam->wb_props[WB_EXTRA_KELVIN].display);
            }
        } else if (cmd.type == CMD_SET_LV_MODE) {
            int new_mode = cmd.slot;
            if (new_mode == 2) {
                r = fuji_pause_liveview(cam, msg, sizeof(msg));
            } else {
                if (!cam->liveview_open) {
                    r = fuji_resume_liveview(cam, msg, sizeof(msg));
                }
                if (new_mode == 1) {
                    snprintf(msg, sizeof(msg), "ECO MODE: 12 FPS (LIGHT)");
                }
            }
        } else if (cmd.type == CMD_TOGGLE_REC) {
            bool was_rec = cam->recording;
            r = fuji_toggle_rec(cam, msg, sizeof(msg));
            pthread_mutex_lock(&g_sh.mu);
            g_sh.rec_pending = false;
            if (r == 0 && cam->recording != was_rec) {
                g_sh.sound_event = cam->recording ? 1 : 2;
            }
            pthread_mutex_unlock(&g_sh.mu);
        } else if (cmd.type == CMD_REFRESH_PROPS) {
            r = fuji_query_props(cam);
            fuji_poll_battery(cam);
            snprintf(msg, sizeof(msg), (r == 0) ? "PROPS SYNCED" : "SYNC ERR");
        } else if (cmd.type == CMD_TOGGLE_LV_QUAL) {
            r = fuji_toggle_lv_quality(cam, msg, sizeof(msg));
            if (r == 2) {
                /* Camera only allows 1 LV_QUAL in this mode -> cycle crisp display sharpen! */
                pthread_mutex_lock(&g_sh.mu);
                g_sh.sharp_mode = (g_sh.sharp_mode + 1) % 3;
                int sm = g_sh.sharp_mode;
                pthread_mutex_unlock(&g_sh.mu);
                snprintf(msg, sizeof(msg), "SHARPEN: %s",
                         sm == 0 ? "OFF" : (sm == 1 ? "LOW (CRISP)" : "HIGH (FOCUS)"));
                r = 0;
            }
        }
        if (r == -1) {
            fuji_disconnect(cam);
            pthread_mutex_lock(&g_sh.mu);
            g_sh.rec_pending = false;
            pthread_mutex_unlock(&g_sh.mu);
            set_toast("CAMERA DISCONNECTED", 2500);
            break;
        }
        sync_cam_snapshot(cam);
        if (msg[0]) set_toast(msg, 1400);
    }
}

/* ---- Background USB + PTP + JPEG decode thread ---- */
static void *cam_worker(void *arg) {
    (void)arg;
    fuji_cam_t cam;
    if (fuji_init(&cam) != 0) {
        pthread_mutex_lock(&g_sh.mu);
        snprintf(g_sh.status, sizeof(g_sh.status), "libusb init failed: %.135s", cam.last_error);
        pthread_mutex_unlock(&g_sh.mu);
        return NULL;
    }

    uint32_t fps_win_t = ticks_ms();
    int fps_frames = 0;
    int empty_polls = 0;
    uint32_t last_poll_t = 0;
    uint32_t last_rec_poll_t = 0;
    uint32_t last_bat_poll_t = 0;
    int poll_slot = 0;
    bool logged_frame_res = false;
    uint32_t yield_until_ms = 0;
    int slow_fetch_streak = 0;
    int yield_events = 0;

    while (!g_sig_quit) {
        pthread_mutex_lock(&g_sh.mu);
        bool want_quit = g_sh.quit;
        bool peak = g_sh.peaking_on;
        bool wb_open = g_sh.wb_menu_open;
        int lv_mode = g_sh.lv_mode;
        int sharp = g_sh.sharp_mode;
        pthread_mutex_unlock(&g_sh.mu);
        if (want_quit) break;

        if (!cam.connected) {
            if (fuji_connect(&cam) == 0) {
                sync_cam_snapshot(&cam);
                set_toast("CAMERA CONNECTED", 2000);
                fps_win_t = ticks_ms();
                fps_frames = 0;
                last_poll_t = ticks_ms();
                last_rec_poll_t = ticks_ms();
                last_bat_poll_t = ticks_ms();
                logged_frame_res = false;
                yield_until_ms = 0;
                slow_fetch_streak = 0;
                yield_events = 0;
            } else {
                sync_cam_snapshot(&cam);
                user_cmd_t dummy;
                while (pop_cmd(&dummy)) {}
                SDL_Delay(700);
                continue;
            }
        }

        process_pending_cmds(&cam);
        if (!cam.connected) continue;

        /* CAM CTRL mode (lv_mode == 2): ZERO USB polling so X-S20 runs at 100% native speed! */
        if (lv_mode == 2) {
            SDL_Delay(25);
            continue;
        }

        uint32_t t0 = ticks_ms();
        const uint8_t *jpg = NULL;
        size_t jpg_len = 0;
        int f_rc = fuji_fetch_liveview(&cam, &jpg, &jpg_len);
        uint32_t fetch_ms = ticks_ms() - t0;

        if (f_rc == -1) {
            fuji_log("LV USB error -> disconnecting");
            fuji_disconnect(&cam);
            sync_cam_snapshot(&cam);
            set_toast("USB LOST - RECONNECTING", 2500);
            SDL_Delay(400);
            continue;
        }

        if (has_pending_cmd()) {
            process_pending_cmds(&cam);
            if (!cam.connected) continue;
        }

        if (f_rc == 0 && jpg && jpg_len > 0) {
            uint32_t td0 = ticks_ms();
            SDL_RWops *rw = SDL_RWFromConstMem(jpg, (int)jpg_len);
            SDL_Surface *src = NULL;
            if (rw) {
                if (g_img_load_jpg) {
                    src = g_img_load_jpg(rw);
                    SDL_RWclose(rw);
                } else {
                    src = g_img_load_rw(rw, 1);
                }
            }
            if (src) {
                SDL_Surface *rgb = NULL;
                bool free_rgb = false;
                if (src->format->format == SDL_PIXELFORMAT_RGB24) {
                    rgb = src;
                } else {
                    rgb = SDL_ConvertSurfaceFormat(src, SDL_PIXELFORMAT_RGB24, 0);
                    SDL_FreeSurface(src);
                    free_rgb = true;
                }
                if (rgb) {
                    if (!logged_frame_res) {
                        fuji_log("LV frame resolution: %dx%d (%zu KB)", rgb->w, rgb->h, jpg_len / 1024u);
                        logged_frame_res = true;
                    }
                    size_t need = (size_t)rgb->w * (size_t)rgb->h * 3u;
                    pthread_mutex_lock(&g_sh.mu);
                    if (need > g_sh.rgb_cap) {
                        uint8_t *nb = (uint8_t *)realloc(g_sh.rgb_buf, need);
                        if (nb) {
                            g_sh.rgb_buf = nb;
                            g_sh.rgb_cap = need;
                        }
                    }
                    if (g_sh.rgb_buf && need <= g_sh.rgb_cap) {
                        if (rgb->pitch == rgb->w * 3) {
                            memcpy(g_sh.rgb_buf, rgb->pixels, need);
                        } else {
                            for (int y = 0; y < rgb->h; y++) {
                                memcpy(g_sh.rgb_buf + (size_t)y * (size_t)rgb->w * 3u,
                                       (const uint8_t *)rgb->pixels + (size_t)y * (size_t)rgb->pitch,
                                       (size_t)rgb->w * 3u);
                            }
                        }
                        if (sharp > 0) {
                            apply_sharpen_rgb24(g_sh.rgb_buf, rgb->w, rgb->h, sharp);
                        }
                        if (peak) {
                            apply_peaking_rgb24(g_sh.rgb_buf, rgb->w, rgb->h);
                        }
                        g_sh.frame_w = rgb->w;
                        g_sh.frame_h = rgb->h;
                        g_sh.frame_seq++;
                        g_sh.last_kb = (int)(jpg_len / 1024u);
                        g_sh.last_fetch_ms = (int)fetch_ms;
                        g_sh.last_decode_ms = (int)(ticks_ms() - td0);
                    }
                    pthread_mutex_unlock(&g_sh.mu);
                    if (free_rgb) SDL_FreeSurface(rgb);
                    else          SDL_FreeSurface(src);
                    fps_frames++;
                }
            }

            /* Smart Yield: if camera body is busy (slow fetch), back off briefly to ~14.5fps */
            if (fetch_ms >= 35u || (fetch_ms >= 22u && ++slow_fetch_streak >= 2)) {
                yield_until_ms = ticks_ms() + 1500u;
                slow_fetch_streak = 0;
                yield_events++;
            } else if (fetch_ms < 22u) {
                slow_fetch_streak = 0;
            }

            /* Camera-friendly frame pacing (matches X-S20 native 24fps = 41.7ms & XControl!):
             * FULL (0): 41ms idle (~24fps), 68ms during Smart Yield (~14.5fps)
             * ECO  (1): 80ms (~12fps) */
            bool in_yield = (lv_mode == 0 && yield_until_ms != 0 &&
                             (int32_t)(yield_until_ms - ticks_ms()) > 0);
            uint32_t target_ms = (lv_mode == 1) ? 80u : (in_yield ? 68u : 41u);
            uint32_t pace_end = t0 + target_ms;
            while (!g_sig_quit && !has_pending_cmd()) {
                uint32_t cur = ticks_ms();
                if ((int32_t)(pace_end - cur) <= 0) break;
                uint32_t nap = pace_end - cur;
                if (nap > 4u) nap = 4u;
                SDL_Delay(nap);
            }
        } else {
            empty_polls++;
            if (cam.lv_empty_streak >= 2) {
                yield_until_ms = ticks_ms() + 1500u;
                yield_events++;
            }
            /* Softer backoff when frame isn't ready so camera body buttons/dials stay responsive */
            uint32_t wait_ms = (cam.lv_empty_streak >= 3) ? 36u : 24u;
            uint32_t pace_end = ticks_ms() + wait_ms;
            while (!g_sig_quit && !has_pending_cmd()) {
                uint32_t cur = ticks_ms();
                if ((int32_t)(pace_end - cur) <= 0) break;
                uint32_t nap = pace_end - cur;
                if (nap > 4u) nap = 4u;
                SDL_Delay(nap);
            }
        }

        uint32_t now = ticks_ms();
        bool in_yield = (lv_mode == 0 && yield_until_ms != 0 &&
                         (int32_t)(yield_until_ms - now) > 0);

        /* Lighter 2-way dial sync: 500ms idle (300ms when WB menu is open for snappy K/R/B) */
        uint32_t poll_interval = wb_open ? 300u : 500u;
        if (!has_pending_cmd() && (now - last_poll_t >= poll_interval)) {
            int max_slots = wb_open ? SLOT_TOTAL : PROP_COUNT;
            if (poll_slot >= max_slots) poll_slot = 0;
            uint32_t prev_wb = cam.props[PROP_WB].current_val;
            int ch = fuji_poll_one_prop(&cam, poll_slot);
            if (ch == 1) {
                if (poll_slot == SLOT_WB &&
                    prev_wb != FUJI_WB_MODE_KELVIN &&
                    cam.props[PROP_WB].current_val == FUJI_WB_MODE_KELVIN &&
                    cam.wb_props[WB_EXTRA_KELVIN].current_val == 0) {
                    fuji_refresh_kelvin(&cam);
                }
                sync_cam_snapshot(&cam);
            } else if (ch == -1) {
                fuji_disconnect(&cam);
                sync_cam_snapshot(&cam);
                continue;
            }
            poll_slot = (poll_slot + 1) % max_slots;
            last_poll_t = now;
        }

        /* Two-way camera-body REC sync every 1200ms (uses single 0xD284 cmd once confirmed!) */
        if (!has_pending_cmd() && (now - last_rec_poll_t >= 1200u)) {
            int rch = fuji_poll_rec_state(&cam);
            if (rch == 1) {
                pthread_mutex_lock(&g_sh.mu);
                g_sh.sound_event = cam.recording ? 1 : 2;
                pthread_mutex_unlock(&g_sh.mu);
                sync_cam_snapshot(&cam);
                set_toast(cam.recording ? "CAM REC STARTED" : "CAM REC STOPPED", 1400);
            } else if (rch == -1) {
                fuji_disconnect(&cam);
                sync_cam_snapshot(&cam);
                continue;
            }
            last_rec_poll_t = now;
        }

        /* Camera battery poll every 10s (deferred while Smart Yield is active) */
        if (!has_pending_cmd() && !in_yield && (now - last_bat_poll_t >= 10000u)) {
            int bch = fuji_poll_battery(&cam);
            if (bch == 1) sync_cam_snapshot(&cam);
            else if (bch == -1) {
                fuji_disconnect(&cam);
                sync_cam_snapshot(&cam);
                continue;
            }
            last_bat_poll_t = now;
        }

        if (now - fps_win_t >= 2000u) {
            float fps = (float)fps_frames * 1000.0f / (float)(now - fps_win_t);
            pthread_mutex_lock(&g_sh.mu);
            g_sh.fps = fps;
            pthread_mutex_unlock(&g_sh.mu);
            fuji_log("LV stats: %.1f fps, %d KB, fetch %d ms, decode %d ms, empty=%d, yield=%d, Q=%u, SH=%d, bat=%d%%, rec=%d",
                     fps, g_sh.last_kb, g_sh.last_fetch_ms, g_sh.last_decode_ms, empty_polls,
                     yield_events, cam.lv_qual_val, sharp, cam.cam_bat_pct, cam.recording ? 1 : 0);
            fps_win_t = now;
            fps_frames = 0;
            empty_polls = 0;
            yield_events = 0;
        }
    }

    fuji_shutdown(&cam);
    return NULL;
}

/* ---- Build static X-S20 WB Shift 2D gradient texture (133x133 = 19 steps * 7px) ---- */
#define GRID_CELL 7
#define GRID_SZ   (19 * GRID_CELL) /* 133 px */

static SDL_Texture *create_wb_grid_texture(SDL_Renderer *ren) {
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, GRID_SZ, GRID_SZ, 24, SDL_PIXELFORMAT_RGB24);
    if (!surf) return NULL;
    uint8_t *px = (uint8_t *)surf->pixels;
    int pitch = surf->pitch;

    for (int y = 0; y < GRID_SZ; y++) {
        /* Top (+9): Blue (+1), Bottom (-9): Amber/Yellow (-1) */
        float b = 1.0f - 2.0f * ((float)y / (float)(GRID_SZ - 1));
        for (int x = 0; x < GRID_SZ; x++) {
            /* Left (-9): Cyan (-1), Right (+9): Red (+1) */
            float r = 2.0f * ((float)x / (float)(GRID_SZ - 1)) - 1.0f;

            /* Authentic Fujifilm WB Shift color plane */
            int cr = (int)(130.0f + r * 115.0f - b * 18.0f);
            int cg = (int)(128.0f - r * 72.0f  - b * 68.0f);
            int cb = (int)(128.0f - r * 35.0f  + b * 120.0f);

            /* Subtle checkerboard grid lines every step, brighter every 3 steps, white center */
            int gx = x / GRID_CELL;
            int gy = y / GRID_CELL;
            if (gx == 9 && (x % GRID_CELL == GRID_CELL / 2)) {
                cr = (cr + 240) / 2; cg = (cg + 240) / 2; cb = (cb + 240) / 2;
            } else if (gy == 9 && (y % GRID_CELL == GRID_CELL / 2)) {
                cr = (cr + 240) / 2; cg = (cg + 240) / 2; cb = (cb + 240) / 2;
            } else if (x % GRID_CELL == 0 || y % GRID_CELL == 0) {
                cr = (cr * 3) / 4; cg = (cg * 3) / 4; cb = (cb * 3) / 4;
            }

            uint8_t *p = px + y * pitch + x * 3;
            p[0] = clamp_u8(cr);
            p[1] = clamp_u8(cg);
            p[2] = clamp_u8(cb);
        }
    }

    SDL_Texture *t = SDL_CreateTextureFromSurface(ren, surf);
    SDL_FreeSurface(surf);
    return t;
}

/* ---- Rendering helpers ---- */
static void draw_frame_guides(SDL_Renderer *ren, SDL_Rect vp, int mode) {
    if (mode == 0 || vp.w <= 0 || vp.h <= 0) return;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, 255, 255, 255, 140);

    if (mode == 1) {
        SDL_RenderDrawLine(ren, vp.x + vp.w / 3, vp.y, vp.x + vp.w / 3, vp.y + vp.h);
        SDL_RenderDrawLine(ren, vp.x + (vp.w * 2) / 3, vp.y, vp.x + (vp.w * 2) / 3, vp.y + vp.h);
        SDL_RenderDrawLine(ren, vp.x, vp.y + vp.h / 3, vp.x + vp.w, vp.y + vp.h / 3);
        SDL_RenderDrawLine(ren, vp.x, vp.y + (vp.h * 2) / 3, vp.x + vp.w, vp.y + (vp.h * 2) / 3);
    } else if (mode == 2) {
        int gw = (vp.h * 9) / 16;
        SDL_Rect r = { vp.x + (vp.w - gw) / 2, vp.y, gw, vp.h };
        SDL_RenderDrawRect(ren, &r);
    } else if (mode == 3) {
        int gw = (vp.h * 4) / 5;
        SDL_Rect r = { vp.x + (vp.w - gw) / 2, vp.y, gw, vp.h };
        SDL_RenderDrawRect(ren, &r);
    } else if (mode == 4) {
        int gh = (int)((double)vp.w / 2.39);
        if (gh < vp.h) {
            SDL_Rect r = { vp.x, vp.y + (vp.h - gh) / 2, vp.w, gh };
            SDL_RenderDrawRect(ren, &r);
        }
    }
}

static void draw_rec_overlay(SDL_Renderer *ren, int vw, int vh, int bar_h,
                             uint32_t now_ms, uint32_t rec_start_ms, bool pending) {
    int max_y = vh - bar_h - 2;
    SDL_Rect r = { 4, 4, vw - 8, max_y - 4 };
    if (r.w < 40 || r.h < 40) return;

    const int thick = 5;
    if (pending) SDL_SetRenderDrawColor(ren, 255, 190, 20, 240);
    else         SDL_SetRenderDrawColor(ren, 240, 25, 25, 255);

    for (int t = 0; t < thick; t++) {
        SDL_Rect b = { r.x + t, r.y + t, r.w - 2 * t, r.h - 2 * t };
        SDL_RenderDrawRect(ren, &b);
    }

    const int arm = 22;
    const int bt = 7;
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x, r.y, arm, bt });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x, r.y, bt, arm });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x + r.w - arm, r.y, arm, bt });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x + r.w - bt, r.y, bt, arm });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x, r.y + r.h - bt, arm, bt });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x, r.y + r.h - arm, bt, arm });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x + r.w - arm, r.y + r.h - bt, arm, bt });
    SDL_RenderFillRect(ren, &(SDL_Rect){ r.x + r.w - bt, r.y + r.h - arm, bt, arm });

    SDL_Rect pill = { r.x + 10, r.y + 22, pending ? 84 : 110, 24 };
    SDL_SetRenderDrawColor(ren, 12, 12, 16, 215);
    SDL_RenderFillRect(ren, &pill);
    SDL_SetRenderDrawColor(ren, pending ? 255 : 240, pending ? 190 : 25, 25, 255);
    SDL_RenderDrawRect(ren, &pill);

    if (pending || ((now_ms / 400u) % 2u == 0u)) {
        SDL_SetRenderDrawColor(ren, 255, pending ? 195 : 35, 30, 255);
        SDL_RenderFillRect(ren, &(SDL_Rect){ pill.x + 7, pill.y + 6, 12, 12 });
    }

    char label[24];
    if (pending) {
        snprintf(label, sizeof(label), "REC...");
    } else {
        uint32_t sec = (now_ms >= rec_start_ms) ? (now_ms - rec_start_ms) / 1000u : 0u;
        snprintf(label, sizeof(label), "REC %02u:%02u", sec / 60u, sec % 60u);
    }
    draw_text_scaled(ren, pill.x + 25, pill.y + 8, label, 1, (SDL_Color){255, 255, 255, 255});
}

static void draw_wb_submenu(SDL_Renderer *ren,
                            int vw, int vh, int bar_h,
                            SDL_Texture *grid_tex,
                            const fuji_prop_t *wb_mode,
                            const fuji_prop_t wb_extra[WB_EXTRA_COUNT],
                            bool wb_has_kelvin) {
    int panel_h = wb_has_kelvin ? 222 : 176;
    int panel_w = 256;
    SDL_Rect panel = { (vw - panel_w) / 2, vh - bar_h - panel_h - 4, panel_w, panel_h };
    SDL_SetRenderDrawColor(ren, 10, 14, 22, 226);
    SDL_RenderFillRect(ren, &panel);
    SDL_SetRenderDrawColor(ren, 100, 190, 255, 240);
    SDL_RenderDrawRect(ren, &panel);

    char hdr[48];
    snprintf(hdr, sizeof(hdr), "WB: %s", wb_mode->display);
    draw_text_scaled(ren, panel.x + 12, panel.y + 6, hdr, 1, (SDL_Color){165, 224, 255, 255});

    int32_t sr = fuji_prop_signed_val(&wb_extra[WB_EXTRA_SHIFT_R]);
    int32_t sb = fuji_prop_signed_val(&wb_extra[WB_EXTRA_SHIFT_B]);
    if (sr < -9) sr = -9;
    if (sr > 9)  sr = 9;
    if (sb < -9) sb = -9;
    if (sb > 9)  sb = 9;

    char sbuf[24];
    snprintf(sbuf, sizeof(sbuf), "R%+d B%+d", (int)sr, (int)sb);
    int sbw = (int)strlen(sbuf) * 8;
    draw_text_scaled(ren, panel.x + panel.w - sbw - 12, panel.y + 6,
                     sbuf, 1, (SDL_Color){255, 242, 185, 255});

    int gy = panel.y + 34;

    if (wb_has_kelvin) {
        SDL_Rect kbox = { panel.x + 16, panel.y + 20, panel.w - 32, 36 };
        SDL_SetRenderDrawColor(ren, 28, 82, 150, 232);
        SDL_RenderFillRect(ren, &kbox);
        SDL_SetRenderDrawColor(ren, 125, 218, 255, 255);
        SDL_RenderDrawRect(ren, &kbox);

        char ktxt[48];
        snprintf(ktxt, sizeof(ktxt), "< %s >", wb_extra[WB_EXTRA_KELVIN].display);
        int kw = (int)strlen(ktxt) * 8 * 2;
        int kx = kbox.x + (kbox.w - kw) / 2;
        if (kx < kbox.x + 6) kx = kbox.x + 6;
        draw_text_scaled(ren, kx, kbox.y + 10, ktxt, 2,
                         wb_extra[WB_EXTRA_KELVIN].available
                             ? (SDL_Color){255, 255, 255, 255}
                             : (SDL_Color){135, 140, 150, 255});
        gy = kbox.y + kbox.h + 18;
    }

    int gx = panel.x + (panel.w - GRID_SZ) / 2;
    SDL_Rect gr = { gx, gy, GRID_SZ, GRID_SZ };

    SDL_Rect frame = { gx - 3, gy - 3, GRID_SZ + 6, GRID_SZ + 6 };
    SDL_SetRenderDrawColor(ren, 125, 218, 255, 255);
    SDL_RenderDrawRect(ren, &frame);
    SDL_Rect frame2 = { gx - 2, gy - 2, GRID_SZ + 4, GRID_SZ + 4 };
    SDL_RenderDrawRect(ren, &frame2);

    if (grid_tex) {
        SDL_RenderCopy(ren, grid_tex, NULL, &gr);
    } else {
        SDL_SetRenderDrawColor(ren, 40, 44, 52, 230);
        SDL_RenderFillRect(ren, &gr);
    }

    draw_text_scaled(ren, gx + GRID_SZ / 2 - 4, gy - 12, "B", 1, (SDL_Color){115, 175, 255, 255});
    draw_text_scaled(ren, gx + GRID_SZ / 2 - 4, gy + GRID_SZ + 4, "A", 1, (SDL_Color){255, 195, 75, 255});
    draw_text_scaled(ren, gx - 14, gy + GRID_SZ / 2 - 4, "C", 1, (SDL_Color){90, 225, 235, 255});
    draw_text_scaled(ren, gx + GRID_SZ + 6, gy + GRID_SZ / 2 - 4, "R", 1, (SDL_Color){255, 100, 100, 255});

    int mx = gx + (sr + 9) * GRID_CELL + GRID_CELL / 2;
    int my = gy + (9 - sb) * GRID_CELL + GRID_CELL / 2;

    SDL_SetRenderDrawColor(ren, 0, 0, 0, 235);
    SDL_RenderFillRect(ren, &(SDL_Rect){ mx - 5, my - 5, 11, 11 });
    SDL_SetRenderDrawColor(ren, 255, 255, 255, 255);
    SDL_RenderFillRect(ren, &(SDL_Rect){ mx - 4, my - 4, 9, 9 });
    SDL_SetRenderDrawColor(ren, 245, 40, 35, 255);
    SDL_RenderFillRect(ren, &(SDL_Rect){ mx - 2, my - 2, 5, 5 });

    draw_text_scaled(ren, panel.x + 16, panel.y + panel.h - 12,
                     "R-STICK: SHIFT   Y: RESET", 1, (SDL_Color){185, 210, 235, 255});
}

/* ---- Self-test mode ---- */
static int run_self_test(void) {
    printf("=== r36h-fuji-monitor v14 --self-test ===\n");
    SDL_version v;
    SDL_GetVersion(&v);
    printf("SDL2 runtime: %d.%d.%d\n", v.major, v.minor, v.patch);

    int img_rc = load_sdl_image();
    printf("libSDL2_image-2.0.so.0: %s (JPG=%s, RW=%s)\n",
           img_rc == 0 ? "OK" : "FAIL",
           g_img_load_jpg ? "yes" : "no",
           g_img_load_rw ? "yes" : "no");

    fuji_cam_t cam;
    int usb_rc = fuji_init(&cam);
    printf("libusb-1.0.so.0 init: %s\n", usb_rc == 0 ? "OK" : cam.last_error);

    char s1[32], s2[32], wb[32], wk[32], sr[32], sb[32];
    fuji_format_shutter_str("1,80.0", s1, sizeof(s1));
    fuji_format_shutter_str("1,48.0", s2, sizeof(s2));
    fuji_format_prop_value(SLOT_WB, 0xD26C, 4, 0x8007, wb, sizeof(wb));
    fuji_format_prop_value(SLOT_WB_KELVIN, 0xD26F, 4, 5600, wk, sizeof(wk));
    fuji_format_prop_value(SLOT_WB_SHIFT_R, 0xD26D, 3, (uint32_t)(uint16_t)(int16_t)-3, sr, sizeof(sr));
    fuji_format_prop_value(SLOT_WB_SHIFT_B, 0xD26E, 3, 2, sb, sizeof(sb));
    printf("Format: SS=%s|%s WB=%s K=%s R=%s B=%s\n", s1, s2, wb, wk, sr, sb);
    printf("TimeParse: '00:00:00'=%d '02:59:50'=%d\n",
           fuji_parse_time_str("00:00:00"),
           fuji_parse_time_str("02:59:50"));

    int bat = read_battery_pct();
    printf("R36H Battery sysfs: %d%%\n", bat);

    if (usb_rc == 0) fuji_shutdown(&cam);
    if (g_img_so) dlclose(g_img_so);
    return (img_rc == 0 && usb_rc == 0) ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--self-test") == 0) {
        return run_self_test();
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    fuji_log_open(LOG_PATH);
    if (load_sdl_image() != 0) {
        fuji_log("FATAL: failed to load libSDL2_image-2.0.so.0");
        fprintf(stderr, "Failed to load libSDL2_image-2.0.so.0\n");
        fuji_log_close();
        return 1;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        fuji_log("FATAL: SDL_Init failed: %s", SDL_GetError());
        fuji_log_close();
        return 1;
    }

    SDL_GameControllerAddMappingsFromFile(GCDB_PATH);
    SDL_ShowCursor(SDL_DISABLE);
    init_rec_audio();

    SDL_Window *win = SDL_CreateWindow("Fuji Monitor",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       SCREEN_W, SCREEN_H, SDL_WINDOW_FULLSCREEN);
    if (!win) {
        fuji_log("FATAL: SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        fuji_log_close();
        return 1;
    }
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) {
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    SDL_Texture *grid_tex = create_wb_grid_texture(ren);
    /* Offscreen transparent HUD targets for zero-overhead 0/90/180/270 OSD rotation! */
    SDL_Texture *hud_land = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                              SDL_TEXTUREACCESS_TARGET, SCREEN_W, SCREEN_H);
    SDL_Texture *hud_port = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                              SDL_TEXTUREACCESS_TARGET, SCREEN_H, SCREEN_W);
    if (hud_land) SDL_SetTextureBlendMode(hud_land, SDL_BLENDMODE_BLEND);
    if (hud_port) SDL_SetTextureBlendMode(hud_port, SDL_BLENDMODE_BLEND);
    fuji_log("HUD rotate targets: land=%s port=%s", hud_land ? "OK" : "FAIL", hud_port ? "OK" : "FAIL");

    SDL_GameController *gc = NULL;
    SDL_Joystick *joy = NULL;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            gc = SDL_GameControllerOpen(i);
            if (gc) {
                fuji_log("Opened GameController: %s", SDL_GameControllerName(gc));
                break;
            }
        }
    }
    if (!gc && SDL_NumJoysticks() > 0) {
        joy = SDL_JoystickOpen(0);
        if (joy) fuji_log("Opened raw Joystick: %s", SDL_JoystickName(joy));
    }

    memset(&g_sh, 0, sizeof(g_sh));
    pthread_mutex_init(&g_sh.mu, NULL);
    snprintf(g_sh.status, sizeof(g_sh.status), "Waiting for Fujifilm camera...");
    g_sh.lv_qual_val = 2;
    g_sh.sharp_mode = 0; /* Locked 24fps default; press R2 for S1/S2 sharpen */
    init_shared_prop_labels();

    pthread_t th;
    pthread_create(&th, NULL, cam_worker, NULL);

    SDL_Texture *tex = NULL;
    int tex_w = 0, tex_h = 0;
    uint32_t last_seq = 0;

    int sel_slot = PROP_APERTURE;
    bool wb_menu_open = false;
    bool wb_has_kelvin = false;
    int zoom_mode = 0;
    bool fill_mode = true;
    int guide_mode = 0;
    int ui_rot = 0;        /* L1: rotate HUD/OSD layout ONLY: 0->90->180->270 (video stays upright!) */
    int flip_mode = 0;     /* R1: flip video: NONE -> H (selfie mirror) -> V -> H+V (180) */
    static const double ui_angles[4]     = { 0.0, 90.0, 180.0, 270.0 };
    static const char *const ui_names[4] = { "HUD LAYOUT: BOTTOM (0)",
                                             "HUD LAYOUT: LEFT (90)",
                                             "HUD LAYOUT: TOP (180)",
                                             "HUD LAYOUT: RIGHT (270)" };
    static const char *const ui_tag[4]   = { "", " UI90", " UI180", " UI270" };
    static const SDL_RendererFlip flip_flags[4] = {
        SDL_FLIP_NONE,
        SDL_FLIP_HORIZONTAL,
        SDL_FLIP_VERTICAL,
        (SDL_RendererFlip)(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL)
    };
    static const char *const flip_names[4] = { "FLIP: NORMAL",
                                               "FLIP: MIRROR (H)",
                                               "FLIP: VERTICAL (V)",
                                               "FLIP: H+V (180)" };
    static const char *const flip_tag[4]   = { "", " FH", " FV", " FHV" };
    static const char *const guide_names[] = { "OFF", "3x3", "9:16", "4:5", "2.39" };
    float pan_x = 0.5f, pan_y = 0.5f;
    bool btn_select = false, btn_start = false;
    bool select_combo_used = false;
    bool start_combo_used = false;
    bool r2_held = false, l2_held = false;
    int  lv_mode = 0;       /* 0=FULL 24fps, 1=ECO 12fps, 2=PAUSED (100% camera body ctrl!) */
    /* Right-Stick 1-step-per-flick state (dominant axis, crisp deadzone + gentle hold repeat) */
    int rs_dir = 0;         /* 0=center, 1=R+, 2=R-, 3=B+, 4=B- */
    uint32_t rs_next_t = 0;
    bool running = true;
    int bat_r36_pct = read_battery_pct();
    uint32_t bat_t = ticks_ms();

    set_toast("WB+B: KELVIN & R-STICK SHIFT GRID", 2600);

    while (running && !g_sig_quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_KEYDOWN) {
                switch (ev.key.keysym.sym) {
                    case SDLK_ESCAPE:
                    case SDLK_q: running = false; break;
                    case SDLK_LEFT:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + PROP_COUNT - 1) % PROP_COUNT;
                        break;
                    case SDLK_RIGHT:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + 1) % PROP_COUNT;
                        break;
                    case SDLK_UP:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, +1);
                        break;
                    case SDLK_DOWN:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, -1);
                        break;
                    case SDLK_RETURN:
                    case SDLK_SPACE:
                    case SDLK_r: push_cmd(CMD_TOGGLE_REC, 0, 0); break;
                    case SDLK_b:
                        if (wb_menu_open) {
                            wb_menu_open = false;
                        } else if (sel_slot == PROP_WB) {
                            pthread_mutex_lock(&g_sh.mu);
                            bool is_k = (g_sh.props[PROP_WB].current_val == FUJI_WB_MODE_KELVIN);
                            bool need_kr = is_k && (g_sh.wb_props[WB_EXTRA_KELVIN].current_val == 0);
                            pthread_mutex_unlock(&g_sh.mu);
                            wb_has_kelvin = is_k;
                            rs_dir = 0; rs_next_t = 0;
                            wb_menu_open = true;
                            if (need_kr) push_cmd(CMD_REFRESH_KELVIN, 0, 0);
                        } else {
                            push_cmd(CMD_REFRESH_PROPS, 0, 0);
                        }
                        break;
                    case SDLK_y:
                        if (wb_menu_open) push_cmd(CMD_RESET_WB_SHIFT, 0, 0);
                        else guide_mode = (guide_mode + 1) % 5;
                        break;
                    case SDLK_p:
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.peaking_on = !g_sh.peaking_on;
                        pthread_mutex_unlock(&g_sh.mu);
                        break;
                    case SDLK_z: zoom_mode = (zoom_mode + 1) % 3; break;
                    case SDLK_f: fill_mode = !fill_mode; break;
                    case SDLK_o:
                        ui_rot = (ui_rot + 1) % 4;
                        set_toast(ui_names[ui_rot], 1200);
                        break;
                    case SDLK_m:
                        flip_mode = (flip_mode + 1) % 4;
                        set_toast(flip_names[flip_mode], 1200);
                        break;
                    case SDLK_e:
                        lv_mode = (lv_mode + 1) % 3;
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.lv_mode = lv_mode;
                        pthread_mutex_unlock(&g_sh.mu);
                        push_cmd(CMD_SET_LV_MODE, lv_mode, 0);
                        break;
                    case SDLK_s: push_cmd(CMD_REFRESH_PROPS, 0, 0); break;
                    case SDLK_v: push_cmd(CMD_TOGGLE_LV_QUAL, 0, 0); break;
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                switch (ev.cbutton.button) {
                    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
                        /* L1: rotate HUD/OSD layout around the screen (0 -> 90 -> 180 -> 270) */
                        ui_rot = (ui_rot + 1) % 4;
                        set_toast(ui_names[ui_rot], 1200);
                        break;
                    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
                        /* R1: cycle Flip NONE -> H (selfie mirror) -> V -> H+V (180) */
                        flip_mode = (flip_mode + 1) % 4;
                        set_toast(flip_names[flip_mode], 1200);
                        break;
                    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + PROP_COUNT - 1) % PROP_COUNT;
                        break;
                    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + 1) % PROP_COUNT;
                        break;
                    case SDL_CONTROLLER_BUTTON_DPAD_UP:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, +1);
                        break;
                    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, -1);
                        break;
                    case SDL_CONTROLLER_BUTTON_A:
                        push_cmd(CMD_TOGGLE_REC, 0, 0);
                        break;
                    case SDL_CONTROLLER_BUTTON_B:
                        if (wb_menu_open) {
                            wb_menu_open = false;
                            set_toast("WB SAVED", 800);
                        } else if (sel_slot == PROP_WB) {
                            pthread_mutex_lock(&g_sh.mu);
                            bool is_k = (g_sh.props[PROP_WB].current_val == FUJI_WB_MODE_KELVIN);
                            bool need_kr = is_k && (g_sh.wb_props[WB_EXTRA_KELVIN].current_val == 0);
                            pthread_mutex_unlock(&g_sh.mu);
                            wb_has_kelvin = is_k;
                            rs_dir = 0; rs_next_t = 0;
                            wb_menu_open = true;
                            if (need_kr) push_cmd(CMD_REFRESH_KELVIN, 0, 0);
                            set_toast(is_k ? "L/R: +-100K | R-STICK: SHIFT | B: OK"
                                           : "R-STICK: SHIFT R/B | Y: RESET | B: OK", 1700);
                        } else {
                            push_cmd(CMD_REFRESH_PROPS, 0, 0);
                        }
                        break;
                    case SDL_CONTROLLER_BUTTON_X:
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.peaking_on = !g_sh.peaking_on;
                        bool pk = g_sh.peaking_on;
                        pthread_mutex_unlock(&g_sh.mu);
                        set_toast(pk ? "PEAKING ON" : "PEAKING OFF", 1000);
                        break;
                    case SDL_CONTROLLER_BUTTON_Y:
                        if (wb_menu_open) {
                            push_cmd(CMD_RESET_WB_SHIFT, 0, 0);
                        } else {
                            guide_mode = (guide_mode + 1) % 5;
                            char t[48];
                            snprintf(t, sizeof(t), "GUIDE: %s", guide_names[guide_mode]);
                            set_toast(t, 1000);
                        }
                        break;
                    case SDL_CONTROLLER_BUTTON_BACK:
                        btn_select = true;
                        select_combo_used = false;
                        break;
                    case SDL_CONTROLLER_BUTTON_START:
                        btn_start = true;
                        start_combo_used = false;
                        if (btn_select) {
                            select_combo_used = true;
                            start_combo_used = true;
                            running = false;
                        }
                        break;
                    default: break;
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONUP) {
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                    if (btn_select && !select_combo_used && !btn_start) {
                        fill_mode = !fill_mode;
                        set_toast(fill_mode ? "VIEW: FULL (NO BARS)" : "VIEW: FIT (FULL FRAME)", 1200);
                    }
                    btn_select = false;
                }
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_START) {
                    if (btn_start && !start_combo_used && !btn_select) {
                        /* Short tap START: cycle FULL (24fps) -> ECO (12fps) -> PAUSE LV (free camera!) */
                        lv_mode = (lv_mode + 1) % 3;
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.lv_mode = lv_mode;
                        pthread_mutex_unlock(&g_sh.mu);
                        push_cmd(CMD_SET_LV_MODE, lv_mode, 0);
                    }
                    btn_start = false;
                }
            } else if (ev.type == SDL_CONTROLLERAXISMOTION) {
                if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
                    if (ev.caxis.value > 16000 && !l2_held) {
                        l2_held = true;
                        zoom_mode = (zoom_mode + 1) % 3;
                        pan_x = 0.5f; pan_y = 0.5f;
                        char t[32];
                        snprintf(t, sizeof(t), "ZOOM %dx", zoom_mode == 0 ? 1 : (zoom_mode == 1 ? 2 : 3));
                        set_toast(t, 900);
                    } else if (ev.caxis.value < 8000) {
                        l2_held = false;
                    }
                } else if (ev.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
                    if (ev.caxis.value > 16000 && !r2_held) {
                        r2_held = true;
                        push_cmd(CMD_TOGGLE_LV_QUAL, 0, 0);
                    } else if (ev.caxis.value < 8000) {
                        r2_held = false;
                    }
                }
            } else if (!gc && ev.type == SDL_JOYBUTTONDOWN) {
                switch (ev.jbutton.button) {
                    case 1:  push_cmd(CMD_TOGGLE_REC, 0, 0); break;
                    case 0:
                        if (wb_menu_open) wb_menu_open = false;
                        else if (sel_slot == PROP_WB) {
                            pthread_mutex_lock(&g_sh.mu);
                            bool is_k = (g_sh.props[PROP_WB].current_val == FUJI_WB_MODE_KELVIN);
                            bool need_kr = is_k && (g_sh.wb_props[WB_EXTRA_KELVIN].current_val == 0);
                            pthread_mutex_unlock(&g_sh.mu);
                            wb_has_kelvin = is_k;
                            rs_dir = 0; rs_next_t = 0;
                            wb_menu_open = true;
                            if (need_kr) push_cmd(CMD_REFRESH_KELVIN, 0, 0);
                        } else push_cmd(CMD_REFRESH_PROPS, 0, 0);
                        break;
                    case 2:
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.peaking_on = !g_sh.peaking_on;
                        pthread_mutex_unlock(&g_sh.mu);
                        break;
                    case 3:
                        if (wb_menu_open) push_cmd(CMD_RESET_WB_SHIFT, 0, 0);
                        else guide_mode = (guide_mode + 1) % 5;
                        break;
                    case 4:
                        ui_rot = (ui_rot + 1) % 4;
                        set_toast(ui_names[ui_rot], 1200);
                        break;
                    case 5:
                        flip_mode = (flip_mode + 1) % 4;
                        set_toast(flip_names[flip_mode], 1200);
                        break;
                    case 6:  zoom_mode = (zoom_mode + 1) % 3; pan_x = 0.5f; pan_y = 0.5f; break;
                    case 7:  push_cmd(CMD_TOGGLE_LV_QUAL, 0, 0); break;
                    case 8:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, +1);
                        break;
                    case 9:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            push_cmd(CMD_STEP_PROP, sel_slot, -1);
                        break;
                    case 10:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, -1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + PROP_COUNT - 1) % PROP_COUNT;
                        break;
                    case 11:
                        if (wb_menu_open && wb_has_kelvin) push_cmd(CMD_STEP_PROP, SLOT_WB_KELVIN, +1);
                        else if (!wb_menu_open)            sel_slot = (sel_slot + 1) % PROP_COUNT;
                        break;
                    case 12: btn_select = true; select_combo_used = false; break;
                    case 13:
                        btn_start = true;
                        start_combo_used = false;
                        if (btn_select) { select_combo_used = true; start_combo_used = true; running = false; }
                        break;
                }
            } else if (!gc && ev.type == SDL_JOYBUTTONUP) {
                if (ev.jbutton.button == 12) {
                    if (btn_select && !select_combo_used && !btn_start) fill_mode = !fill_mode;
                    btn_select = false;
                }
                if (ev.jbutton.button == 13) {
                    if (btn_start && !start_combo_used && !btn_select) {
                        lv_mode = (lv_mode + 1) % 3;
                        pthread_mutex_lock(&g_sh.mu);
                        g_sh.lv_mode = lv_mode;
                        pthread_mutex_unlock(&g_sh.mu);
                        push_cmd(CMD_SET_LV_MODE, lv_mode, 0);
                    }
                    btn_start = false;
                }
            }
        }

        if (zoom_mode > 0) {
            int16_t ax = 0, ay = 0;
            if (gc) {
                ax = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
                ay = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
            } else if (joy) {
                ax = SDL_JoystickGetAxis(joy, 0);
                ay = SDL_JoystickGetAxis(joy, 1);
            }
            if (abs(ax) > 4500) pan_x += (float)ax / 32768.0f * 0.015f;
            if (abs(ay) > 4500) pan_y += (float)ay / 32768.0f * 0.015f;
            if (pan_x < 0.0f) pan_x = 0.0f;
            if (pan_x > 1.0f) pan_x = 1.0f;
            if (pan_y < 0.0f) pan_y = 0.0f;
            if (pan_y > 1.0f) pan_y = 1.0f;
        }

        /* Sync wb_menu_open to cam_worker so K/R/B polling pauses when WB menu is closed */
        pthread_mutex_lock(&g_sh.mu);
        g_sh.wb_menu_open = wb_menu_open;
        pthread_mutex_unlock(&g_sh.mu);

        uint32_t now = ticks_ms();

        /* Right-Stick 1-step-per-flick control for 2D WB Shift grid!
         * Dominant axis only: flick once -> move 1 step; hold >450ms -> gentle 220ms repeat.
         * Never snaps back to (0,0) on release and ignores small drift/bumps. */
        if (wb_menu_open) {
            int16_t rx = 0, ry = 0;
            if (gc) {
                rx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX);
                ry = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY);
            } else if (joy) {
                rx = SDL_JoystickGetAxis(joy, 2);
                ry = SDL_JoystickGetAxis(joy, 3);
            }
            float nx = (float)rx / 32767.0f;
            float ny = (float)ry / 32767.0f;
            float ax = fabsf(nx);
            float ay = fabsf(ny);

            int cur_dir = 0;
            if (ax >= 0.58f || ay >= 0.58f) {
                if (ax >= ay) cur_dir = (nx > 0.0f) ? 1 : 2; /* R+ / R- */
                else          cur_dir = (ny < 0.0f) ? 3 : 4; /* B+ (Up) / B- (Down) */
            } else if (ax <= 0.28f && ay <= 0.28f) {
                cur_dir = 0;
            } else {
                /* Hysteresis band: keep previous armed/idle state */
                cur_dir = (rs_dir != 0) ? rs_dir : 0;
            }

            if (cur_dir == 0) {
                rs_dir = 0;
                rs_next_t = 0;
            } else if (cur_dir != rs_dir) {
                rs_dir = cur_dir;
                rs_next_t = now + 450u; /* initial delay before hold-repeat */
                if (cur_dir == 1)      push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_R, +1);
                else if (cur_dir == 2) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_R, -1);
                else if (cur_dir == 3) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_B, +1);
                else if (cur_dir == 4) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_B, -1);
            } else if (rs_next_t != 0 && (int32_t)(now - rs_next_t) >= 0) {
                rs_next_t = now + 220u; /* gentle repeat rate when held */
                if (cur_dir == 1)      push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_R, +1);
                else if (cur_dir == 2) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_R, -1);
                else if (cur_dir == 3) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_B, +1);
                else if (cur_dir == 4) push_cmd(CMD_STEP_PROP, SLOT_WB_SHIFT_B, -1);
            }
        } else {
            rs_dir = 0;
            rs_next_t = 0;
        }

        if (now - bat_t >= 5000u) {
            bat_r36_pct = read_battery_pct();
            bat_t = now;
        }

        bool connected, recording, rec_pending, rec_pending_target, peaking;
        uint32_t rec_start_ms, toast_until, lv_qual;
        int cam_bat_pct, sharp_mode, sfx_ev;
        float fps;
        int last_kb, last_fetch_ms, last_decode_ms, fw, fh;
        char status[160], toast[96];
        fuji_prop_t props[PROP_COUNT];
        fuji_prop_t wb_props[WB_EXTRA_COUNT];

        pthread_mutex_lock(&g_sh.mu);
        connected = g_sh.connected;
        recording = g_sh.recording;
        rec_pending = g_sh.rec_pending;
        rec_pending_target = g_sh.rec_pending_target;
        rec_start_ms = g_sh.rec_start_ms;
        lv_qual = g_sh.lv_qual_val;
        cam_bat_pct = g_sh.cam_bat_pct;
        sharp_mode = g_sh.sharp_mode;
        peaking = g_sh.peaking_on;
        sfx_ev = g_sh.sound_event;
        g_sh.sound_event = 0;
        fps = g_sh.fps;
        last_kb = g_sh.last_kb;
        last_fetch_ms = g_sh.last_fetch_ms;
        last_decode_ms = g_sh.last_decode_ms;
        snprintf(status, sizeof(status), "%s", g_sh.status);
        snprintf(toast, sizeof(toast), "%s", g_sh.toast);
        toast_until = g_sh.toast_until_ms;
        memcpy(props, g_sh.props, sizeof(props));
        memcpy(wb_props, g_sh.wb_props, sizeof(wb_props));
        fw = g_sh.frame_w;
        fh = g_sh.frame_h;
        if (g_sh.frame_seq != last_seq && g_sh.rgb_buf && fw > 0 && fh > 0) {
            if (!tex || tex_w != fw || tex_h != fh) {
                if (tex) SDL_DestroyTexture(tex);
                tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24,
                                        SDL_TEXTUREACCESS_STREAMING, fw, fh);
                tex_w = fw;
                tex_h = fh;
            }
            if (tex) {
                SDL_UpdateTexture(tex, NULL, g_sh.rgb_buf, fw * 3);
            }
            last_seq = g_sh.frame_seq;
        }
        pthread_mutex_unlock(&g_sh.mu);

        if (sfx_ev == 1)      play_rec_chime(true);
        else if (sfx_ev == 2) play_rec_chime(false);

        /* ---- 1. Render live video straight on screen (flip via R1 for selfie!) ---- */
        SDL_SetRenderTarget(ren, NULL);
        SDL_SetRenderDrawColor(ren, 8, 8, 10, 255);
        SDL_RenderClear(ren);

        SDL_Rect full = { 0, 0, SCREEN_W, SCREEN_H };
        SDL_Rect dst = full;

        if (tex && tex_w > 0 && tex_h > 0 && connected) {
            double src_ar = (double)tex_w / (double)tex_h;
            double scr_ar = (double)SCREEN_W / (double)SCREEN_H;
            SDL_Rect src = { 0, 0, tex_w, tex_h };

            if (fill_mode) {
                if (src_ar > scr_ar) {
                    int crop_w = (int)round((double)tex_h * scr_ar);
                    if (crop_w > tex_w) crop_w = tex_w;
                    src.x = (tex_w - crop_w) / 2;
                    src.w = crop_w;
                } else if (src_ar < scr_ar) {
                    int crop_h = (int)round((double)tex_w / scr_ar);
                    if (crop_h > tex_h) crop_h = tex_h;
                    src.y = (tex_h - crop_h) / 2;
                    src.h = crop_h;
                }
                dst = full;
            } else {
                if (src_ar > scr_ar) {
                    dst.h = (int)round((double)SCREEN_W / src_ar);
                    dst.y = (SCREEN_H - dst.h) / 2;
                } else {
                    dst.w = (int)round((double)SCREEN_H * src_ar);
                    dst.x = (SCREEN_W - dst.w) / 2;
                }
            }

            if (zoom_mode > 0) {
                float z = (zoom_mode == 1) ? 2.0f : 3.0f;
                int zw = (int)((float)src.w / z);
                int zh = (int)((float)src.h / z);
                int bx = src.x;
                int by = src.y;
                src.x = bx + (int)((float)(src.w - zw) * pan_x);
                src.y = by + (int)((float)(src.h - zh) * pan_y);
                src.w = zw;
                src.h = zh;
            }

            SDL_RenderCopyEx(ren, tex, &src, &dst, 0.0, NULL, flip_flags[flip_mode]);
            draw_frame_guides(ren, dst, guide_mode);
        } else {
            draw_text_scaled(ren, 190, 195, "FUJI MONITOR", 2, (SDL_Color){220,220,230,255});
            draw_text_scaled(ren, 40, 232, status, 1, (SDL_Color){160,180,200,255});
            draw_text_scaled(ren, 60, 254, "Camera: USB TETHER SHOOTING AUTO + COMM ON", 1, (SDL_Color){130,140,155,255});
            draw_text_scaled(ren, 60, 272, "Cable : OTG C->A adapter + A->C data cable", 1, (SDL_Color){130,140,155,255});
        }

        /* ---- 2. Render ALL HUD/OSD overlays onto transparent rotated target ---- */
        bool is_port = (ui_rot == 1 || ui_rot == 3);
        SDL_Texture *hud_tex = is_port ? hud_port : hud_land;
        int vw = is_port ? SCREEN_H : SCREEN_W;  /* 480 when vertical, 640 when horizontal */
        int vh = is_port ? SCREEN_W : SCREEN_H;  /* 640 when vertical, 480 when horizontal */
        int bar_h = is_port ? 58 : BAR_H;
        bool use_hud_tex = (hud_tex != NULL && SDL_SetRenderTarget(ren, hud_tex) == 0);
        if (use_hud_tex) {
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
            SDL_RenderClear(ren);
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        } else {
            /* Fallback directly on screen if target textures unsupported */
            vw = SCREEN_W; vh = SCREEN_H; bar_h = BAR_H; is_port = false;
        }

        if (recording || (rec_pending && rec_pending_target)) {
            draw_rec_overlay(ren, vw, vh, bar_h, now, rec_start_ms, rec_pending);
        }

        /* Top-left telemetry badge */
        if (connected && lv_mode == 2) {
            const char *pt = "LV PAUSED (CAM CTRL) - TAP START";
            int pw = (int)strlen(pt) * 8 + 12;
            SDL_SetRenderDrawColor(ren, 120, 75, 10, 220);
            SDL_RenderFillRect(ren, &(SDL_Rect){ 6, 4, pw, 16 });
            draw_text_scaled(ren, 12, 8, pt, 1, (SDL_Color){255, 235, 165, 255});
        } else if (connected) {
            char top_l[128];
            if (is_port) {
                snprintf(top_l, sizeof(top_l), "%.1fFPS %dKB%s%s%s%s%s%s",
                         fps, last_kb,
                         lv_mode == 1 ? " ECO" : "",
                         sharp_mode == 1 ? " S1" : (sharp_mode == 2 ? " S2" : ""),
                         ui_tag[ui_rot],
                         flip_tag[flip_mode],
                         zoom_mode == 1 ? " Z2" : (zoom_mode == 2 ? " Z3" : ""),
                         peaking ? " PK" : "");
            } else {
                snprintf(top_l, sizeof(top_l), "%.1fFPS %dx%d %dKB Q%u%s%s %s%s%s%s%s%s",
                         fps, tex_w, tex_h, last_kb, lv_qual,
                         lv_mode == 1 ? " ECO" : "",
                         sharp_mode == 1 ? " S1" : (sharp_mode == 2 ? " S2" : ""),
                         fill_mode ? "FILL" : "FIT",
                         ui_tag[ui_rot],
                         flip_tag[flip_mode],
                         zoom_mode == 1 ? " Z2x" : (zoom_mode == 2 ? " Z3x" : ""),
                         peaking ? " PK" : "",
                         guide_mode ? " GR" : "");
            }
            int tl_w = (int)strlen(top_l) * 8 + 10;
            SDL_SetRenderDrawColor(ren, 10, 12, 16, 155);
            SDL_RenderFillRect(ren, &(SDL_Rect){ 6, 4, tl_w, 16 });
            draw_text_scaled(ren, 11, 8, top_l, 1, (SDL_Color){220, 245, 225, 255});
            (void)last_fetch_ms;
            (void)last_decode_ms;
        } else {
            SDL_SetRenderDrawColor(ren, 10, 12, 16, 175);
            SDL_RenderFillRect(ren, &(SDL_Rect){ 6, 4, 84, 16 });
            draw_text_scaled(ren, 11, 8, "NO CAMERA", 1, (SDL_Color){255, 175, 90, 255});
        }

        /* Top-right dual battery badge: R36H + Camera */
        {
            char r_txt[20], c_txt[20];
            if (bat_r36_pct >= 0) snprintf(r_txt, sizeof(r_txt), "R36:%d%%", bat_r36_pct);
            else                  snprintf(r_txt, sizeof(r_txt), "R36:--");
            if (connected && cam_bat_pct >= 0) snprintf(c_txt, sizeof(c_txt), "CAM:%d%%", cam_bat_pct);
            else                               snprintf(c_txt, sizeof(c_txt), "CAM:--");

            int rw = (int)strlen(r_txt) * 8;
            int cw_b = (int)strlen(c_txt) * 8;
            int sep = 12;
            int total_w = rw + sep + cw_b + 12;
            int bx = vw - total_w - 6;

            SDL_SetRenderDrawColor(ren, 10, 12, 16, 165);
            SDL_RenderFillRect(ren, &(SDL_Rect){ bx, 4, total_w, 16 });

            SDL_Color rc = (bat_r36_pct >= 0 && bat_r36_pct <= 15) ? (SDL_Color){255, 85, 85, 255}
                         : (bat_r36_pct >= 0 && bat_r36_pct <= 25) ? (SDL_Color){255, 200, 75, 255}
                                                                   : (SDL_Color){215, 232, 245, 255};
            SDL_Color cc = (cam_bat_pct >= 0 && cam_bat_pct <= 15) ? (SDL_Color){255, 85, 85, 255}
                         : (cam_bat_pct >= 0 && cam_bat_pct <= 25) ? (SDL_Color){255, 200, 75, 255}
                                                                   : (SDL_Color){165, 240, 195, 255};
            draw_text_scaled(ren, bx + 6, 8, r_txt, 1, rc);
            draw_text_scaled(ren, bx + 6 + rw + 2, 8, "|", 1, (SDL_Color){120, 130, 145, 255});
            draw_text_scaled(ren, bx + 6 + rw + sep, 8, c_txt, 1, cc);
        }

        /* Toast pill floating near top */
        if (toast[0] && now < toast_until) {
            int tw = (int)strlen(toast) * 8 + 14;
            SDL_Rect tr = { (vw - tw) / 2, 26, tw, 20 };
            SDL_SetRenderDrawColor(ren, 16, 20, 26, 215);
            SDL_RenderFillRect(ren, &tr);
            SDL_SetRenderDrawColor(ren, 90, 175, 255, 225);
            SDL_RenderDrawRect(ren, &tr);
            draw_text_scaled(ren, tr.x + 7, tr.y + 6, toast, 1, (SDL_Color){255, 255, 255, 255});
        }

        /* Visual WB Shift 2D Grid Sub-menu */
        if (wb_menu_open) {
            draw_wb_submenu(ren, vw, vh, bar_h, grid_tex, &props[PROP_WB], wb_props, wb_has_kelvin);
        }

        /* Translucent bottom bar (adapts cleanly to 640px wide OR 480px portrait!) */
        SDL_SetRenderDrawColor(ren, 10, 12, 16, 178);
        SDL_RenderFillRect(ren, &(SDL_Rect){ 0, vh - bar_h, vw, bar_h });

        const int gap = 5;
        const int cw = is_port ? ((vw - 16 - gap * 3) / 4) : 152;
        const int ch = is_port ? 40 : CARD_H;

        for (int i = 0; i < PROP_COUNT; i++) {
            SDL_Rect card = { 8 + i * (cw + gap), vh - bar_h + 3, cw, ch };
            bool sel = (!wb_menu_open && i == sel_slot) || (wb_menu_open && i == PROP_WB);
            if (sel) {
                SDL_SetRenderDrawColor(ren, 28, 78, 145, 215);
                SDL_RenderFillRect(ren, &card);
                SDL_SetRenderDrawColor(ren, 110, 200, 255, 255);
                SDL_RenderDrawRect(ren, &card);
            } else {
                SDL_SetRenderDrawColor(ren, 20, 24, 30, 170);
                SDL_RenderFillRect(ren, &card);
                SDL_SetRenderDrawColor(ren, 90, 100, 115, 175);
                SDL_RenderDrawRect(ren, &card);
            }
            static const char *const fallback_lbl[PROP_COUNT] = { "F", "SS", "ISO", "WB" };
            const char *plbl = props[i].label ? props[i].label : fallback_lbl[i];

            char wb_disp[32];
            const char *dval = props[i].display;
            if (i == PROP_WB && props[i].available &&
                props[i].current_val == FUJI_WB_MODE_KELVIN &&
                wb_props[WB_EXTRA_KELVIN].available) {
                snprintf(wb_disp, sizeof(wb_disp), "%s", wb_props[WB_EXTRA_KELVIN].display);
                dval = wb_disp;
            }

            if (is_port) {
                /* Stacked layout for crisp portrait cards (112x40) */
                draw_text_scaled(ren, card.x + 6, card.y + 4, plbl, 1,
                                 sel ? (SDL_Color){160, 220, 255, 255} : (SDL_Color){165, 175, 190, 255});
                if (i == PROP_WB) {
                    draw_text_scaled(ren, card.x + card.w - 11, card.y + 4,
                                     wb_menu_open ? "v" : ">", 1, (SDL_Color){140, 215, 255, 255});
                }
                int sc = (strlen(dval) <= 6) ? 2 : 1;
                int val_w = (int)strlen(dval) * 8 * sc;
                int vx = card.x + (card.w - val_w) / 2;
                if (vx < card.x + 3) vx = card.x + 3;
                int vy = (sc == 2) ? card.y + 18 : card.y + 22;
                draw_text_scaled(ren, vx, vy, dval, sc,
                                 props[i].available ? (SDL_Color){255, 255, 255, 255}
                                                    : (SDL_Color){120, 125, 135, 255});
            } else {
                draw_text_scaled(ren, card.x + 6, card.y + 11, plbl, 1,
                                 sel ? (SDL_Color){160, 220, 255, 255} : (SDL_Color){165, 175, 190, 255});
                int lx = card.x + (int)strlen(plbl) * 8 + 11;
                int val_scale = (strlen(dval) <= 6) ? 2 : 1;
                int val_y = (val_scale == 2) ? card.y + 7 : card.y + 11;
                draw_text_scaled(ren, lx, val_y, dval, val_scale,
                                 props[i].available ? (SDL_Color){255, 255, 255, 255}
                                                    : (SDL_Color){120, 125, 135, 255});
                if (i == PROP_WB) {
                    draw_text_scaled(ren, card.x + card.w - 11, card.y + 11,
                                     wb_menu_open ? "v" : ">", 1, (SDL_Color){140, 215, 255, 255});
                }
            }
        }

        /* Context-aware 100% English hotkey legend bar */
        const char *legend = is_port
            ? (wb_menu_open
                ? (wb_has_kelvin
                    ? "WB K|LR:+-100K RS:SHFT L1:UI R1:FLP Y:RST A:REC B:OK"
                    : "WB|RS:SHFT R/B L1:UI R1:FLP Y:RST A:REC B:OK")
                : (sel_slot == PROP_WB
                    ? "LR:SEL UD:ADJ A:REC B:WB+ L1:UI R1:FLP ST:ECO S+S:EX"
                    : "LR:SEL UD:ADJ A:REC B:SYN L1:UI R1:FLP ST:ECO S+S:EX"))
            : (wb_menu_open
                ? (wb_has_kelvin
                    ? "WB K | LR:+-100K  RS:SHIFT  L1:UI  R1:FLIP  Y:RST  A:REC  B:OK"
                    : "WB   | RS:SHIFT R/B  L1:UI  R1:FLIP  Y:RST 0,0  A:REC  B:OK")
                : (sel_slot == PROP_WB
                    ? "LR:SEL UD:ADJ A:REC B:WB+  L1:UI R1:FLIP L2:Z R2:SHP ST:ECO SEL+ST:EX"
                    : "LR:SEL UD:ADJ A:REC B:SYNC L1:UI R1:FLIP L2:Z R2:SHP ST:ECO SEL+ST:EX"));
        int leg_w = (int)strlen(legend) * 8;
        int leg_x = (vw - leg_w) / 2;
        if (leg_x < 2) leg_x = 2;
        draw_text_scaled(ren, leg_x, vh - 11, legend, 1, (SDL_Color){195, 210, 228, 255});

        /* ---- 3. Composite rotated HUD texture over straight live video ---- */
        if (use_hud_tex) {
            SDL_SetRenderTarget(ren, NULL);
            SDL_Rect hdst = { (SCREEN_W - vw) / 2, (SCREEN_H - vh) / 2, vw, vh };
            SDL_RenderCopyEx(ren, hud_tex, NULL, &hdst, ui_angles[ui_rot], NULL, SDL_FLIP_NONE);
        }

        SDL_RenderPresent(ren);
    }

    pthread_mutex_lock(&g_sh.mu);
    g_sh.quit = true;
    pthread_mutex_unlock(&g_sh.mu);
    pthread_join(th, NULL);

    if (hud_land) SDL_DestroyTexture(hud_land);
    if (hud_port) SDL_DestroyTexture(hud_port);
    if (grid_tex) SDL_DestroyTexture(grid_tex);
    if (tex) SDL_DestroyTexture(tex);
    shutdown_rec_audio();
    if (gc) SDL_GameControllerClose(gc);
    if (joy) SDL_JoystickClose(joy);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();

    pthread_mutex_lock(&g_sh.mu);
    free(g_sh.rgb_buf);
    g_sh.rgb_buf = NULL;
    pthread_mutex_unlock(&g_sh.mu);
    pthread_mutex_destroy(&g_sh.mu);

    if (g_img_so) dlclose(g_img_so);
    fuji_log_close();
    return 0;
}
