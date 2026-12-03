// epd_v24.cpp - ED047TC1 driver for the LilyGo T5 4.7" Plus V2.4 built on
// FastEPD 2.2.0 (ESP32-S3 LCD i80 peripheral + DMA for the 8-bit pixel bus).
//
// FastEPD has no preset for this board (BB_PANEL_LILYGO_T5PRO is the newer
// PCA9555/TPS65185 "Pro" board), so we register a custom panel with the V2.4
// pin map and reuse FastEPD's LilyGo 74HCT4094 row-control procedure. The
// panel-definition values follow vulnersCom/VulnCast's tested V2.4 port.
// FastEPD provides the bus/DMA, power and row plumbing; the waveforms
// (differential DU / GL updates, full refresh, clears) are implemented here.
//
// Shift register bits (FastEPD naming / LilyGo naming):
//   0x80 OE   0x40 MODE   0x20 PWR_EN (LilyGo: ep_scan_direction)
//   0x10 STV  0x08 NEG_EN 0x04 POS_EN 0x02 PWR_DISABLE  0x01 LE
// LilyGo's and FastEPD's own power-off leave PWR_EN set, which keeps the boost
// stage biased while idle. Our power-off always ends with the register zeroed.

#include "epd_v24.h"

#include <stdlib.h>
#include <string.h>

#include "FastEPD.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "rom/ets_sys.h"
#include "soc/gpio_reg.h"

// FastEPD internals with external linkage (compiled in FastEPD.cpp).
extern int bbepIOInit(FASTEPDSTATE *pState);
extern int bbepSetPanelSize(FASTEPDSTATE *pState, int width, int height, int flags, int iVCOM);
extern int bbepEinkPower(FASTEPDSTATE *pState, int bOn);
extern void bbepRowControl(FASTEPDSTATE *pState, int iType);
extern void bbepWriteRow(FASTEPDSTATE *pState, uint8_t *pData, int iLen, int bRowStep);
extern void bbepSendShiftData(FASTEPDSTATE *pState);
extern int LilyGoEinkPower(void *pBBEP, int bOn);
extern int LilyGoIOInit(void *pBBEP);

#define SR_PWR_EN 0x20
#define ROW_BYTES (EPDV_WIDTH / 2)  // 4bpp source bytes per row
#define OUT_BYTES (EPDV_WIDTH / 4)  // 2bpp drive codes per row
#define FB_BYTES (ROW_BYTES * EPDV_HEIGHT)
#define GRAY_PASSES 8  // size of FastEPD's (unused) gray matrix
#define MAX_PASSES 48

// Drive timing. A pixel keeps the voltage of its last row write until the row
// is written again, so a frame's drive strength is set by the frame PERIOD,
// not by the gate-on time. All frames therefore scan the full panel (so every
// row gets the same pulse) and can optionally be padded to frame_us.
//   du          frames to take a pixel white -> black
//   white_extra extra lighten frames (white is the harder direction)
//   gray_code[n] darken frames from white for 4bpp level n (panel gamma;
//               tunable via epd.config(gray=...))
static int frame_us = 0;  // 0 = no padding (a full scan is ~18 ms)
// Measured on the V2.4 panel at ~18 ms/frame: 1 frame = light gray, 2 = mid,
// 3 = dark, 4 = near black, >= 5 black. ~6 distinct shades; the UI palette
// (0, 4, 8, 12, 15) maps to black / dark / mid / light / white.
static uint8_t gray_code[16] = {0, 4, 4, 4, 3, 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 0};

// FastEPD wants a gray matrix to build its own tables; we drive grays ourselves.
static const uint8_t v24Matrix[16 * GRAY_PASSES] = {0};

static BBPANELDEF v24Def = {
    .width = EPDV_WIDTH,
    .height = EPDV_HEIGHT,
    .bus_speed = 20000000,
    .flags = BB_PANEL_FLAG_SLOW_SPH,
    .data = {8, 1, 2, 3, 4, 5, 6, 7, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED,
             BB_NOT_USED, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED},
    .bus_width = 8,
    .ioPWR = BB_NOT_USED,
    .ioSPV = BB_NOT_USED,
    .ioCKV = 38,
    .ioSPH = 40,
    .ioOE = BB_NOT_USED,
    .ioLE = BB_NOT_USED,
    .ioCL = 41,
    .ioPWR_Good = BB_NOT_USED,
    .ioSDA = 13,       // CFG_DATA
    .ioSCL = 12,       // CFG_CLK
    .ioShiftSTR = 0,   // CFG_STR
    .ioShiftMask = 0,
    .ioDCDummy = 46,   // unused GPIO the LCD peripheral needs for D/C
    .pGrayMatrix = v24Matrix,
    .iMatrixSize = sizeof(v24Matrix),
    .iLinePadding = 16,
    .iVCOM = -1600,
};

static FASTEPDSTATE st;
static uint8_t *front;  // what is on the panel
static uint8_t *back;   // next frame (== st.pCurrent)
static bool inited, front_valid;
static int du_passes = 5, gl_reset_passes = 0, white_extra = 3;
// lut[pass][(old << 4) | new] -> 2-bit drive code (1 darken, 2 lighten)
static uint8_t lut[MAX_PASSES][256];

static void send_shift(uint8_t v) {
    st.shift_data = v;
    bbepSendShiftData(&st);
}

// Same as bbepSendShiftData() but with direct register writes: FastEPD's
// gpio_set_level() version costs ~25 us per row, most of the frame time.
// CFG_DATA=13, CFG_CLK=12, CFG_STR=0 (all < 32).
#define SR_DATA (1u << 13)
#define SR_CLK (1u << 12)
#define SR_STR (1u << 0)
static inline void IRAM_ATTR send_shift_fast(uint8_t v) {
    REG_WRITE(GPIO_OUT_W1TC_REG, SR_STR);
    for (int i = 0; i < 8; i++, v <<= 1) {
        REG_WRITE(GPIO_OUT_W1TC_REG, SR_CLK);
        REG_WRITE((v & 0x80) ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, SR_DATA);
        REG_WRITE(GPIO_OUT_W1TS_REG, SR_CLK);
    }
    REG_WRITE(GPIO_OUT_W1TS_REG, SR_STR);
}

// FastEPD's LilyGoRowControl() with the fast shift-register writes.
static void V24RowControl(void *p, int mode) {
    FASTEPDSTATE *s = (FASTEPDSTATE *)p;
    gpio_num_t ckv = (gpio_num_t)s->panelDef.ioCKV;
    if (mode == ROW_START) {
        send_shift_fast(s->shift_data |= 0x40);  // MODE on
        gpio_set_level(ckv, 1);
        ets_delay_us(7);
        send_shift_fast(s->shift_data &= ~0x10);  // STV low
        ets_delay_us(10);
        gpio_set_level(ckv, 0);
        gpio_set_level(ckv, 1);
        ets_delay_us(8);
        send_shift_fast(s->shift_data |= 0x10);  // STV high
        ets_delay_us(10);
        gpio_set_level(ckv, 0);
        gpio_set_level(ckv, 1);
        ets_delay_us(18);
        gpio_set_level(ckv, 0);
        gpio_set_level(ckv, 1);
    } else if (mode == ROW_STEP) {
        gpio_set_level(ckv, 0);
        send_shift_fast(s->shift_data | 0x01);  // latch the row
        send_shift_fast(s->shift_data);
    }
}

static int V24EinkPower(void *p, int on) {
    FASTEPDSTATE *s = (FASTEPDSTATE *)p;
    if (on == s->pwr_on) return BBEP_SUCCESS;
    if (on) {
        send_shift(0x02 | SR_PWR_EN);  // PWR_EN first, rails still disabled
        ets_delay_us(100);
        LilyGoEinkPower(p, 1);  // OE, !PWR_DISABLE, NEG, POS, STV (keeps PWR_EN)
    } else {
        LilyGoEinkPower(p, 0);  // POS off, NEG off, PWR_DISABLE, OE off, STV off
        send_shift(0x00);       // and clear PWR_EN + everything else
        gpio_set_level((gpio_num_t)s->panelDef.ioCKV, 0);
        gpio_set_level((gpio_num_t)s->panelDef.ioSPH, 0);
    }
    return BBEP_SUCCESS;
}

static int V24IOInit(void *p) {
    int rc = LilyGoIOInit(p);
    send_shift(0x00);  // idle: everything off
    return rc;
}

// Darkness of a 4bpp value in darken frames from white.
static inline int dark_of(int v) { return v == 0 ? du_passes : v == 15 ? 0 : gray_code[v]; }

// Build lut[] for one update; returns the number of frames T (the slowest
// transition). Only changed pixels (old != new) are driven. pairs[o] = bitmask
// of new values that pixels with old value o change to.
//   black target (DU: any target < 8): darken du frames (saturating).
//   white target (DU: any target >= 8): lighten dark_of(old) + white_extra
//       frames - enough to saturate from that start (white is the weaker
//       direction, hence the extra frames; from black = du + white_extra).
//   gray target (GL): move RELATIVELY by d = dark_of(new) - dark_of(old)
//       frames: darken the last d frames or lighten the first -d. (With
//       gl_reset > 0 non-white starts are first lightened for `reset` frames
//       and then darkened from white.) Relative moves can drift slightly; the
//       periodic full refresh resets that.
static int frames_for(int mode, int reset, int o, int n) {
    if (n == 0 || (mode == EPDV_MODE_DU && n < 8)) return du_passes;
    if (n == 15 || mode == EPDV_MODE_DU) return dark_of(o) + white_extra;
    if (reset && o != 15) return reset + gray_code[n];
    return abs(dark_of(n) - dark_of(o));
}

static int build_lut(int mode, int reset, const uint16_t *pairs) {
    int T = 0;
    for (int o = 0; o < 16; o++) {
        for (int n = 0; n < 16; n++) {
            if (o == n || !(pairs[o] & (1 << n))) continue;
            int f = frames_for(mode, reset, o, n);
            if (f > T) T = f;
        }
    }
    if (T > MAX_PASSES) T = MAX_PASSES;
    for (int p = 0; p < T; p++) {
        for (int i = 0; i < 256; i++) {
            int o = i >> 4, n = i & 15;
            uint8_t c = 0;
            if (o != n) {
                int f = frames_for(mode, reset, o, n);
                if (n == 0 || (mode == EPDV_MODE_DU && n < 8)) {
                    c = (p < f) ? 1 : 0;
                } else if (n == 15 || mode == EPDV_MODE_DU) {
                    c = (p < f) ? 2 : 0;
                } else if (reset && o != 15) {
                    c = (p >= T - gray_code[n]) ? 1 : (p < reset) ? 2 : 0;
                } else {
                    int d = dark_of(n) - dark_of(o);
                    c = (d > 0 && p >= T - d) ? 1 : (d < 0 && p < -d) ? 2 : 0;
                }
            }
            lut[p][i] = c;
        }
    }
    return T;
}

// Frames that drive EVERY pixel with `code` (clears / repair sweeps).
static int build_fill(int frames, uint8_t code, int at) {
    for (int p = at; p < at + frames && p < MAX_PASSES; p++) memset(lut[p], code, 256);
    return at + frames > MAX_PASSES ? MAX_PASSES : at + frames;
}

// Drive `passes` frames using lut[], rows y0..y1 and output bytes ox0..ox1
// (4 px each). Everything else gets neutral drive. Ends with a neutral frame.
static void run_passes(int passes, int y0, int y1, int ox0, int ox1) {
    const int last = EPDV_HEIGHT - 1;
    for (int pass = 0; pass <= passes; pass++) {
        const uint8_t *L = (pass < passes) ? lut[pass] : NULL;  // final pass = neutral
        int off = 0;
        int64_t t0 = esp_timer_get_time();
        bbepRowControl(&st, ROW_START);
        for (int i = 0; i <= last; i++) {
            uint8_t *d = &st.dma_buf[off];
            memset(d, 0, OUT_BYTES);
            if (L && i >= y0 && i <= y1) {
                const uint8_t *o = front + i * ROW_BYTES + ox0 * 2;
                const uint8_t *n = back + i * ROW_BYTES + ox0 * 2;
                for (int ox = ox0; ox <= ox1; ox++, o += 2, n += 2) {
                    uint8_t a = o[0], b = n[0], c = o[1], e = n[1];
                    d[ox] = (L[(a & 0xf0) | (b >> 4)] << 6) | (L[((a & 0x0f) << 4) | (b & 0x0f)] << 4) |
                            (L[(c & 0xf0) | (e >> 4)] << 2) | L[((c & 0x0f) << 4) | (e & 0x0f)];
                }
            }
            bbepWriteRow(&st, d, OUT_BYTES, i != 0);
            off ^= OUT_BYTES;
        }
        ets_delay_us(230);
        if (L && frame_us) {  // optional padding: longer frame = stronger pulse
            while (esp_timer_get_time() - t0 < frame_us) {
            }
        }
    }
}

static int64_t now_us(void) { return esp_timer_get_time(); }

extern "C" int epdv_init(void) {
    if (inited) return 0;
    memset(&st, 0, sizeof(st));
    st.iPanelType = BB_PANEL_CUSTOM;
    memcpy(&st.panelDef, &v24Def, sizeof(BBPANELDEF));
    st.pfnEinkPower = V24EinkPower;
    st.pfnIOInit = V24IOInit;
    st.pfnRowControl = V24RowControl;
    if (bbepIOInit(&st) != BBEP_SUCCESS) return -1;
    if (bbepSetPanelSize(&st, EPDV_WIDTH, EPDV_HEIGHT, BB_PANEL_FLAG_SLOW_SPH, -1600) != BBEP_SUCCESS) return -2;
    st.mode = BB_MODE_4BPP;
    back = st.pCurrent;
    front = (uint8_t *)heap_caps_aligned_alloc(16, FB_BYTES, MALLOC_CAP_SPIRAM);
    if (!front) return -3;
    memset(front, 0xff, FB_BYTES);
    memset(back, 0xff, FB_BYTES);
    front_valid = false;
    inited = true;
    return 0;
}

static uint16_t levels_in(const uint8_t *fb) {
    uint16_t m = 0;
    for (int i = 0; i < FB_BYTES && m != 0xffff; i++) {
        m |= (1 << (fb[i] >> 4)) | (1 << (fb[i] & 15));
    }
    return m;
}

// Every pixel: darken `frames`, then lighten `frames` + white_extra.
static void sweep_black_white(int cycles) {
    int n = du_passes + white_extra;
    for (int c = 0; c < cycles; c++) {
        int k = build_fill(n, 1, 0);
        k = build_fill(n + white_extra, 2, k);
        run_passes(k, 0, EPDV_HEIGHT - 1, 0, OUT_BYTES - 1);
    }
}

extern "C" int epdv_full(const uint8_t *fb) {
    int64_t t = now_us();
    if (fb != back) memcpy(back, fb, FB_BYTES);
    bbepEinkPower(&st, 1);
    sweep_black_white(1);  // black -> white ...
    memset(front, 0xff, FB_BYTES);
    uint16_t pairs[16] = {0};
    pairs[15] = levels_in(back);  // everything starts from white
    int passes = build_lut(EPDV_MODE_GL, 0, pairs);
    run_passes(passes, 0, EPDV_HEIGHT - 1, 0, OUT_BYTES - 1);  // ... -> image
    bbepEinkPower(&st, 0);
    memcpy(front, back, FB_BYTES);
    front_valid = true;
    return (int)((now_us() - t) / 1000);
}

static void copy_rect(uint8_t *dst, const uint8_t *src, const epdv_rect_t *r) {
    int x0 = r->x, y0 = r->y, x1 = r->x + r->w, y1 = r->y + r->h;  // exclusive ends
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > EPDV_WIDTH) x1 = EPDV_WIDTH;
    if (y1 > EPDV_HEIGHT) y1 = EPDV_HEIGHT;
    x0 &= ~1;
    x1 = (x1 + 1) & ~1;
    if (x0 >= x1 || y0 >= y1) return;
    for (int y = y0; y < y1; y++) {
        memcpy(dst + y * ROW_BYTES + x0 / 2, src + y * ROW_BYTES + x0 / 2, (x1 - x0) / 2);
    }
}

extern "C" int epdv_update(const uint8_t *fb, const epdv_rect_t *rects, int n, int mode, epdv_result_t *res) {
    memset(res, 0, sizeof(*res));
    if (mode == EPDV_MODE_GC16 || !front_valid) {
        if (rects) {  // take only the requested areas, keep the rest as it is
            memcpy(back, front, FB_BYTES);
            for (int i = 0; i < n; i++) copy_rect(back, fb, &rects[i]);
            res->ms = epdv_full(back);
        } else {
            res->ms = epdv_full(fb);
        }
        res->mode = EPDV_MODE_GC16;
        res->box.w = EPDV_WIDTH;
        res->box.h = EPDV_HEIGHT;
        return 0;
    }
    int64_t t = now_us();
    if (rects) {
        for (int i = 0; i < n; i++) copy_rect(back, fb, &rects[i]);
    } else {
        memcpy(back, fb, FB_BYTES);
    }
    // Damage tracking: bounding box of changed pixels + what kind of change.
    int y0 = EPDV_HEIGHT, y1 = -1, b0 = ROW_BYTES, b1 = -1;
    bool gray = false;
    uint16_t pairs[16] = {0};  // pairs[old] = mask of new values
    for (int y = 0; y < EPDV_HEIGHT; y++) {
        const uint8_t *o = front + y * ROW_BYTES, *nw = back + y * ROW_BYTES;
        if (memcmp(o, nw, ROW_BYTES) == 0) continue;
        if (y < y0) y0 = y;
        y1 = y;
        for (int b = 0; b < ROW_BYTES; b++) {
            uint8_t ob = o[b], nb = nw[b];
            if (ob == nb) continue;
            if (b < b0) b0 = b;
            if (b > b1) b1 = b;
            for (int s = 4; s >= 0; s -= 4) {
                int on = (ob >> s) & 15, nn = (nb >> s) & 15;
                if (on == nn) continue;
                pairs[on] |= 1 << nn;
                if (nn != 0 && nn != 15) gray = true;
            }
        }
    }
    if (y1 < 0) return 0;  // nothing changed: panel stays unpowered
    if (mode == EPDV_MODE_AUTO) mode = gray ? EPDV_MODE_GL : EPDV_MODE_DU;
    int passes = build_lut(mode, gl_reset_passes, pairs);

    bbepEinkPower(&st, 1);
    run_passes(passes, y0, y1, b0 / 2, b1 / 2);
    bbepEinkPower(&st, 0);

    for (int y = y0; y <= y1; y++) {
        memcpy(front + y * ROW_BYTES, back + y * ROW_BYTES, ROW_BYTES);
    }
    res->ms = (int)((now_us() - t) / 1000);
    if (res->ms == 0) res->ms = 1;
    res->mode = mode;
    res->box.x = b0 * 2;
    res->box.y = y0;
    res->box.w = (b1 - b0 + 1) * 2;
    res->box.h = y1 - y0 + 1;
    return 0;
}

extern "C" int epdv_clear(int cycles) {
    int64_t t = now_us();
    bbepEinkPower(&st, 1);
    sweep_black_white(cycles < 1 ? 1 : cycles);
    bbepEinkPower(&st, 0);
    memset(front, 0xff, FB_BYTES);
    memset(back, 0xff, FB_BYTES);
    front_valid = true;
    return (int)((now_us() - t) / 1000);
}

extern "C" void epdv_invalidate(void) { front_valid = false; }

extern "C" void epdv_power(int on) { bbepEinkPower(&st, on ? 1 : 0); }

extern "C" void epdv_pwr_en(int on) {
    if (st.pwr_on) return;  // rails are on, PWR_EN already set
    send_shift(on ? SR_PWR_EN : 0x00);
}

extern "C" uint8_t epdv_shift_reg(void) { return st.shift_data; }

extern "C" void epdv_set_passes(int du, int gl_reset, int wx, int fus) {
    if (du >= 1 && du <= 30) du_passes = du;
    if (gl_reset >= 0 && gl_reset <= 30) gl_reset_passes = gl_reset;
    if (wx >= 0 && wx <= 16) white_extra = wx;
    if (fus == 0 || (fus >= 1000 && fus <= 50000)) frame_us = fus;
}

extern "C" void epdv_get_passes(int *du, int *gl_reset, int *wx, int *fus) {
    *du = du_passes;
    *gl_reset = gl_reset_passes;
    *wx = white_extra;
    *fus = frame_us;
}

extern "C" void epdv_set_gray(const int *code16) {
    for (int i = 1; i < 15; i++) gray_code[i] = code16[i] < 0 ? 0 : code16[i] > 30 ? 30 : code16[i];
}

extern "C" void epdv_get_gray(int *code16) {
    for (int i = 0; i < 16; i++) code16[i] = gray_code[i];
}

