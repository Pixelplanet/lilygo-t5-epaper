// epd_v24.h - C API of the FastEPD-based ED047TC1 driver for the
// LilyGo T5 4.7" Plus V2.4 (ESP32-S3, 74HCT4094 control shift register).
//
// Framebuffers are 4bpp, 2 px/byte, upper nibble = left pixel, 0 = black,
// 15 = white (MicroPython framebuf.GS4_HMSB). That is byte-identical to
// FastEPD's 4bpp layout.
//
// The driver keeps two PSRAM framebuffers:
//   front - what is physically on the panel right now
//   back  - the next frame (FastEPD's pCurrent buffer)
// Partial updates diff back against front and drive ONLY changed pixels, so
// the rest of the panel receives neutral (no-op) drive and stays untouched.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPDV_WIDTH 960
#define EPDV_HEIGHT 540

// Update modes.
#define EPDV_MODE_AUTO 0  // DU if every changed pixel targets black/white, else GL
#define EPDV_MODE_DU 1    // 1-bit direct update: changed pixels -> black (<8) / white
#define EPDV_MODE_GL 2    // grayscale partial: gray waveform on changed pixels only
#define EPDV_MODE_GC16 3  // full-screen flash (black -> white -> gray redraw)

typedef struct {
    int x, y, w, h;
} epdv_rect_t;

typedef struct {
    int ms;          // wall time of the panel update (0 = nothing changed)
    int mode;        // mode actually used
    epdv_rect_t box; // bounding box of changed pixels
} epdv_result_t;

int epdv_init(void);  // 0 on success; idempotent
// Full ghost-free refresh of the whole panel from `fb`. Returns ms.
int epdv_full(const uint8_t *fb);
// Differential update. `rects` limits which areas of `fb` are taken (NULL =
// whole frame). Returns 0 on success.
int epdv_update(const uint8_t *fb, const epdv_rect_t *rects, int n, int mode, epdv_result_t *res);
// Drive the whole panel to white with `cycles` black/white sweeps. Returns ms.
int epdv_clear(int cycles);
// Mark the panel contents unknown: the next epdv_update() becomes a full one.
void epdv_invalidate(void);

void epdv_power(int on);   // high-voltage rails on/off (off = register zeroed)
void epdv_pwr_en(int on);  // PWR_EN only (no HV rails), e.g. for the battery divider
uint8_t epdv_shift_reg(void);

// Waveform tuning (< 0 = keep): du = frames white->black, gl_reset = 0 for
// relative gray moves, else frames that first seat gray targets at white, white_extra = extra lighten frames,
// frame_us = minimum frame period (0 = as fast as the bus allows).
void epdv_set_passes(int du, int gl_reset, int white_extra, int frame_us);
void epdv_get_passes(int *du, int *gl_reset, int *white_extra, int *frame_us);
// code16[n] = darken frames from white for 4bpp level n (0/15 fixed).
void epdv_set_gray(const int *code16);
void epdv_get_gray(int *code16);

#ifdef __cplusplus
}
#endif
