// modepd.c - MicroPython `epd` module for the LilyGo T5 4.7" Plus V2.4.
//
// Backed by FastEPD 2.2.0 (ESP32-S3 LCD i80 DMA) through epd_v24.cpp.
//
//     epd.init()
//     epd.display(buf)                       # full ghost-free refresh (GC16, flashes)
//     epd.update(buf, rects=None, mode=MODE_AUTO)
//         differential update of changed pixels only, no flash. Returns
//         (ms, mode_used, x, y, w, h), or None when nothing changed.
//     epd.clear(cycles=1)                    # whole panel -> white
//     epd.repair(cycles=4)                   # charge-neutralising sweeps -> white
//     epd.invalidate()                       # next update() becomes a full refresh
//     epd.power_on() / epd.power_off()       # HV rails; off zeros the 74HCT4094
//     epd.pwr_en(on)                         # PWR_EN only (battery divider)
//     epd.shift_reg()                        # current 74HCT4094 byte (diagnostics)
//     epd.config(du=, gl_reset=, white_extra=, frame_us=, gray=) -> dict
//         waveform tuning; gray = darken frames from white per 4bpp level
//     epd.display_partial(buf, x, y, w, h, clear=True)   # legacy -> update()
//     epd.display_partial_many(buf, [(x, y, w, h[, clear]), ...])  # legacy -> update()
//     epd.WIDTH / epd.HEIGHT / epd.MODE_AUTO / MODE_DU / MODE_GL / MODE_GC16
//
// Buffers are full-screen framebuf.GS4_HMSB (upper nibble = left pixel,
// 0 = black .. 15 = white). Every panel operation is wrapped in
// power_on -> drive -> power_off inside the driver.

#include <string.h>

#include "py/runtime.h"
#include "py/obj.h"

#include "epd_v24.h"

#define FB_BYTES ((size_t)(EPDV_WIDTH / 2) * EPDV_HEIGHT)
#define MAX_RECTS 32

static const uint8_t *get_fb(mp_obj_t o) {
    mp_buffer_info_t bi;
    mp_get_buffer_raise(o, &bi, MP_BUFFER_READ);
    if (bi.len < FB_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("framebuffer too small"));
    }
    return (const uint8_t *)bi.buf;
}

static void check_init(void) {
    int rc = epdv_init();
    if (rc != 0) {
        mp_raise_msg_varg(&mp_type_OSError, MP_ERROR_TEXT("epd init failed (%d)"), rc);
    }
}

// Parse a sequence of (x, y, w, h[, ...]) tuples. Returns count.
static int get_rects(mp_obj_t seq, epdv_rect_t *out) {
    size_t n;
    mp_obj_t *items;
    mp_obj_get_array(seq, &n, &items);
    int k = 0;
    for (size_t i = 0; i < n && k < MAX_RECTS; i++) {
        size_t tn;
        mp_obj_t *t;
        mp_obj_get_array(items[i], &tn, &t);
        if (tn < 4) {
            continue;
        }
        out[k].x = mp_obj_get_int(t[0]);
        out[k].y = mp_obj_get_int(t[1]);
        out[k].w = mp_obj_get_int(t[2]);
        out[k].h = mp_obj_get_int(t[3]);
        k++;
    }
    if (n > MAX_RECTS) {  // too many: fall back to one union box
        int x0 = out[0].x, y0 = out[0].y, x1 = x0 + out[0].w, y1 = y0 + out[0].h;
        for (size_t i = 0; i < n; i++) {
            size_t tn;
            mp_obj_t *t;
            mp_obj_get_array(items[i], &tn, &t);
            if (tn < 4) {
                continue;
            }
            int x = mp_obj_get_int(t[0]), y = mp_obj_get_int(t[1]);
            int xe = x + mp_obj_get_int(t[2]), ye = y + mp_obj_get_int(t[3]);
            x0 = x < x0 ? x : x0;
            y0 = y < y0 ? y : y0;
            x1 = xe > x1 ? xe : x1;
            y1 = ye > y1 ? ye : y1;
        }
        out[0] = (epdv_rect_t){x0, y0, x1 - x0, y1 - y0};
        k = 1;
    }
    return k;
}

static mp_obj_t do_update(const uint8_t *fb, const epdv_rect_t *rects, int n, int mode) {
    check_init();
    epdv_result_t r;
    epdv_update(fb, rects, n, mode, &r);
    if (r.ms == 0) {
        return mp_const_none;
    }
    mp_obj_t t[6] = {
        mp_obj_new_int(r.ms), mp_obj_new_int(r.mode),
        mp_obj_new_int(r.box.x), mp_obj_new_int(r.box.y),
        mp_obj_new_int(r.box.w), mp_obj_new_int(r.box.h),
    };
    return mp_obj_new_tuple(6, t);
}

static mp_obj_t epd_init_(void) {
    check_init();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_init_obj, epd_init_);

static mp_obj_t epd_display_(mp_obj_t buf) {
    const uint8_t *fb = get_fb(buf);
    check_init();
    return mp_obj_new_int(epdv_full(fb));
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_display_obj, epd_display_);

static mp_obj_t epd_update_(size_t n_args, const mp_obj_t *pos, mp_map_t *kw) {
    enum { ARG_buf, ARG_rects, ARG_mode };
    static const mp_arg_t allowed[] = {
        { MP_QSTR_buf, MP_ARG_REQUIRED | MP_ARG_OBJ, {.u_obj = MP_OBJ_NULL} },
        { MP_QSTR_rects, MP_ARG_OBJ, {.u_obj = mp_const_none} },
        { MP_QSTR_mode, MP_ARG_INT, {.u_int = EPDV_MODE_AUTO} },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(n_args, pos, kw, MP_ARRAY_SIZE(allowed), allowed, a);
    const uint8_t *fb = get_fb(a[ARG_buf].u_obj);
    if (a[ARG_rects].u_obj == mp_const_none) {
        return do_update(fb, NULL, 0, a[ARG_mode].u_int);
    }
    epdv_rect_t rects[MAX_RECTS];
    int n = get_rects(a[ARG_rects].u_obj, rects);
    if (n == 0) {
        return mp_const_none;
    }
    return do_update(fb, rects, n, a[ARG_mode].u_int);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(epd_update_obj, 1, epd_update_);

// Legacy API: clear/additive flags are no longer needed - the differential
// update both darkens and lightens exactly the pixels that changed.
static mp_obj_t epd_display_partial_(size_t n_args, const mp_obj_t *args) {
    const uint8_t *fb = get_fb(args[0]);
    epdv_rect_t r = {mp_obj_get_int(args[1]), mp_obj_get_int(args[2]),
                     mp_obj_get_int(args[3]), mp_obj_get_int(args[4])};
    do_update(fb, &r, 1, EPDV_MODE_AUTO);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_display_partial_obj, 5, 6, epd_display_partial_);

static mp_obj_t epd_display_partial_many_(mp_obj_t buf, mp_obj_t regions) {
    const uint8_t *fb = get_fb(buf);
    epdv_rect_t rects[MAX_RECTS];
    int n = get_rects(regions, rects);
    if (n) {
        do_update(fb, rects, n, EPDV_MODE_AUTO);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(epd_display_partial_many_obj, epd_display_partial_many_);

static mp_obj_t epd_clear_(size_t n_args, const mp_obj_t *args) {
    check_init();
    return mp_obj_new_int(epdv_clear(n_args ? mp_obj_get_int(args[0]) : 1));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_clear_obj, 0, 1, epd_clear_);

static mp_obj_t epd_repair_(size_t n_args, const mp_obj_t *args) {
    check_init();
    return mp_obj_new_int(epdv_clear(n_args ? mp_obj_get_int(args[0]) : 4));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epd_repair_obj, 0, 2, epd_repair_);

static mp_obj_t epd_invalidate_(void) {
    epdv_invalidate();
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_invalidate_obj, epd_invalidate_);

static mp_obj_t epd_power_on_(void) {
    check_init();
    epdv_power(1);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_power_on_obj, epd_power_on_);

static mp_obj_t epd_power_off_(void) {
    check_init();
    epdv_power(0);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_power_off_obj, epd_power_off_);

static mp_obj_t epd_pwr_en_(mp_obj_t on) {
    check_init();
    epdv_pwr_en(mp_obj_is_true(on));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epd_pwr_en_obj, epd_pwr_en_);

static mp_obj_t epd_shift_reg_(void) {
    return mp_obj_new_int(epdv_shift_reg());
}
static MP_DEFINE_CONST_FUN_OBJ_0(epd_shift_reg_obj, epd_shift_reg_);

static void get_ints(mp_obj_t seq, int *out, size_t n) {
    size_t len;
    mp_obj_t *items;
    mp_obj_get_array(seq, &len, &items);
    if (len != n) {
        mp_raise_ValueError(MP_ERROR_TEXT("wrong number of entries"));
    }
    for (size_t i = 0; i < n; i++) {
        out[i] = mp_obj_get_int(items[i]);
    }
}

static mp_obj_t ints_tuple(const int *v, size_t n) {
    mp_obj_t t[16];
    for (size_t i = 0; i < n; i++) {
        t[i] = mp_obj_new_int(v[i]);
    }
    return mp_obj_new_tuple(n, t);
}

static mp_obj_t epd_config_(size_t n_args, const mp_obj_t *pos, mp_map_t *kw) {
    enum { ARG_du, ARG_gl_reset, ARG_white_extra, ARG_frame_us, ARG_gray };
    static const mp_arg_t allowed[] = {
        { MP_QSTR_du, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_gl_reset, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_white_extra, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_frame_us, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = -1} },
        { MP_QSTR_gray, MP_ARG_KW_ONLY | MP_ARG_OBJ, {.u_obj = mp_const_none} },
    };
    mp_arg_val_t a[MP_ARRAY_SIZE(allowed)];
    mp_arg_parse_all(n_args, pos, kw, MP_ARRAY_SIZE(allowed), allowed, a);
    epdv_set_passes(a[ARG_du].u_int, a[ARG_gl_reset].u_int, a[ARG_white_extra].u_int, a[ARG_frame_us].u_int);
    int code[16];
    if (a[ARG_gray].u_obj != mp_const_none) {
        get_ints(a[ARG_gray].u_obj, code, 16);
        epdv_set_gray(code);
    }
    int du, glr, wx, fus;
    epdv_get_passes(&du, &glr, &wx, &fus);
    epdv_get_gray(code);
    mp_obj_t dict = mp_obj_new_dict(5);
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_du), mp_obj_new_int(du));
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_gl_reset), mp_obj_new_int(glr));
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_white_extra), mp_obj_new_int(wx));
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_gray), ints_tuple(code, 16));
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_frame_us), mp_obj_new_int(fus));
    return dict;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(epd_config_obj, 0, epd_config_);

static const mp_rom_map_elem_t epd_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_epd) },
    { MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&epd_init_obj) },
    { MP_ROM_QSTR(MP_QSTR_display), MP_ROM_PTR(&epd_display_obj) },
    { MP_ROM_QSTR(MP_QSTR_update), MP_ROM_PTR(&epd_update_obj) },
    { MP_ROM_QSTR(MP_QSTR_display_partial), MP_ROM_PTR(&epd_display_partial_obj) },
    { MP_ROM_QSTR(MP_QSTR_display_partial_many), MP_ROM_PTR(&epd_display_partial_many_obj) },
    { MP_ROM_QSTR(MP_QSTR_clear), MP_ROM_PTR(&epd_clear_obj) },
    { MP_ROM_QSTR(MP_QSTR_repair), MP_ROM_PTR(&epd_repair_obj) },
    { MP_ROM_QSTR(MP_QSTR_invalidate), MP_ROM_PTR(&epd_invalidate_obj) },
    { MP_ROM_QSTR(MP_QSTR_power_on), MP_ROM_PTR(&epd_power_on_obj) },
    { MP_ROM_QSTR(MP_QSTR_power_off), MP_ROM_PTR(&epd_power_off_obj) },
    { MP_ROM_QSTR(MP_QSTR_pwr_en), MP_ROM_PTR(&epd_pwr_en_obj) },
    { MP_ROM_QSTR(MP_QSTR_shift_reg), MP_ROM_PTR(&epd_shift_reg_obj) },
    { MP_ROM_QSTR(MP_QSTR_config), MP_ROM_PTR(&epd_config_obj) },
    { MP_ROM_QSTR(MP_QSTR_WIDTH), MP_ROM_INT(EPDV_WIDTH) },
    { MP_ROM_QSTR(MP_QSTR_HEIGHT), MP_ROM_INT(EPDV_HEIGHT) },
    { MP_ROM_QSTR(MP_QSTR_MODE_AUTO), MP_ROM_INT(EPDV_MODE_AUTO) },
    { MP_ROM_QSTR(MP_QSTR_MODE_DU), MP_ROM_INT(EPDV_MODE_DU) },
    { MP_ROM_QSTR(MP_QSTR_MODE_GL), MP_ROM_INT(EPDV_MODE_GL) },
    { MP_ROM_QSTR(MP_QSTR_MODE_GC16), MP_ROM_INT(EPDV_MODE_GC16) },
};
static MP_DEFINE_CONST_DICT(epd_module_globals, epd_module_globals_table);

const mp_obj_module_t epd_user_cmodule = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&epd_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_epd, epd_user_cmodule);
