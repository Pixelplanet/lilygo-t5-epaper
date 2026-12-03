# display.py - Display abstraction for the ED047TC1 e-paper (540x960, 16 gray).
#
# The drawing surface is a 4-bpp grayscale framebuffer (framebuf.GS4_HMSB).
# All drawing in the app/UI goes through this class so the hardware specifics
# live in exactly one place.
#
# === HW BINDING ===========================================================
# The actual panel push is delegated to a backend `epd` module:
#   * On the device this is the LilyGo C driver (Option A firmware).
#   * In the desktop simulator it is sim/epd.py, which renders to a Tk window.
# The LilyGo firmware's exact symbol names vary between builds; if `epd` is
# present but uses different names, adapt ONLY the _Backend class below.
# ==========================================================================
import framebuf

import config

# Grayscale palette (GS4: 0=black .. 15=white)
BLACK = 0
DARK = 4
GRAY = 8
LIGHT = 12
WHITE = 15

# Refresh modes
FULL = 0      # full refresh: black -> white -> 16-level redraw (flashes, de-ghosts)
PARTIAL = 1   # flash-free differential update of the region (darkens AND lightens)
ADD = 2       # legacy alias of PARTIAL (the differential update needs no clear)
FAST = 3      # like PARTIAL but forced 1-bit (changed pixels -> black/white only)


class _Backend:
    """Thin wrapper around whatever `epd` module is available.

    Current firmware (FastEPD-based) exposes epd.update(): a differential
    update that drives only pixels that differ from what is on the panel. Older
    firmware (LilyGo-EPD47) only has display()/display_partial(); those paths
    are kept so new Python still runs on an old firmware image.
    """

    def __init__(self, width, height):
        self.width = width
        self.height = height
        self.available = False
        self.diff = False
        self.last = None  # result of the last update: (ms, mode, x, y, w, h)
        try:
            import epd
            self._epd = epd
            if hasattr(epd, "init"):
                epd.init()
            self.available = True
            self.diff = hasattr(epd, "update")
        except Exception as e:  # noqa: BLE001
            print("display: no `epd` backend (", e, ") - draw-only mode")
            self._epd = None

    def full(self, buffer):
        if not self.available:
            return
        try:
            if not self.diff and hasattr(self._epd, "clear"):
                self._epd.clear()  # legacy display() cannot erase on its own
            self._epd.display(buffer)
        except Exception as e:  # noqa: BLE001
            print("display: full refresh failed:", e)

    def update(self, buffer, rects, mode=PARTIAL):
        """Push changed pixels inside `rects` ([(x, y, w, h)], None = all).

        Returns True if the panel changed, False if there was nothing to do.
        """
        if not self.available:
            return False
        e = self._epd
        try:
            if self.diff:
                m = e.MODE_DU if mode == FAST else e.MODE_AUTO
                self.last = e.update(buffer, rects, m)
                return self.last is not None
            if rects is None:
                rects = [(0, 0, self.width, self.height)]
            if hasattr(e, "display_partial_many"):
                e.display_partial_many(buffer, [(x, y, w, h, 1) for (x, y, w, h) in rects])
            else:
                for (x, y, w, h) in rects:
                    e.display_partial(buffer, x, y, w, h, True)
            return True
        except Exception as ex:  # noqa: BLE001
            print("display: update failed:", ex)
            return False

    def clear(self):
        if self.available and hasattr(self._epd, "clear"):
            try:
                self._epd.clear()
            except Exception:
                pass

    def repair(self, cycles=4, delay=50):
        """Run the charge-neutralization sweep over the whole panel.

        Drives every pixel through alternating full-voltage black<->white
        cycles to disperse trapped electrophoretic particles, removing ghost
        boundary lines and gray burn-in.
        """
        if self.available and hasattr(self._epd, "repair"):
            try:
                self._epd.repair(cycles, delay)
                return True
            except Exception as e:  # noqa: BLE001
                print("display: repair failed:", e)
        return False

    def power_off(self):
        if self.available and hasattr(self._epd, "power_off"):
            try:
                self._epd.power_off()
            except Exception:
                pass


class Display:
    def __init__(self, width=config.DISPLAY_WIDTH, height=config.DISPLAY_HEIGHT):
        self.width = width
        self.height = height
        stride_bytes = (width + 1) // 2  # GS4 packs 2 px / byte
        self.buffer = bytearray(stride_bytes * height)
        self.fb = framebuf.FrameBuffer(self.buffer, width, height, framebuf.GS4_HMSB)
        self.backend = _Backend(width, height)
        # Flash-free partial updates since the last full refresh.
        self.partial_count = 0
        self.deghost_every = getattr(config, "DISPLAY_DEGHOST_EVERY", 15)
        self.deghost_max = getattr(config, "DISPLAY_DEGHOST_MAX", 60)
        self.fill(WHITE)

    # --- primitives (delegate to framebuf) -----------------------------------
    def fill(self, color=WHITE):
        self.fb.fill(color)

    def pixel(self, x, y, color):
        self.fb.pixel(x, y, color)

    def hline(self, x, y, w, color):
        self.fb.hline(x, y, w, color)

    def vline(self, x, y, h, color):
        self.fb.vline(x, y, h, color)

    def line(self, x1, y1, x2, y2, color):
        self.fb.line(x1, y1, x2, y2, color)

    def rect(self, x, y, w, h, color):
        self.fb.rect(x, y, w, h, color)

    def fill_rect(self, x, y, w, h, color):
        self.fb.fill_rect(x, y, w, h, color)

    @staticmethod
    def _inset(k, h, r):
        """Horizontal inset of row k (0..h-1) of a rounded rect of height h."""
        if k >= h - r:
            k = h - 1 - k
        if k >= r:
            return 0
        yy = r - k - 0.5
        return r - int((r * r - yy * yy) ** 0.5 + 0.5)

    def rounded_rect(self, x, y, w, h, color, r=8, fill=False, thick=1):
        r = max(0, min(r, w // 2, h // 2))
        fb = self.fb
        if thick > 1 and not fill:
            # Solid ring, row by row: no pinholes in the corners.
            t = min(thick, w // 2, h // 2)
            ri = max(0, r - t)
            for k in range(h):
                o = self._inset(k, h, r)
                if k < t or k >= h - t:
                    fb.hline(x + o, y + k, w - 2 * o, color)
                else:
                    i = t + self._inset(k - t, h - 2 * t, ri)
                    fb.hline(x + o, y + k, i - o, color)
                    fb.hline(x + w - i, y + k, i - o, color)
            return
        if fill:
            fb.fill_rect(x, y + r, w, h - 2 * r, color)
            for dy in range(r):
                dx = self._inset(dy, h, r)
                fb.hline(x + dx, y + dy, w - 2 * dx, color)
                fb.hline(x + dx, y + h - 1 - dy, w - 2 * dx, color)
            return
        fb.hline(x + r, y, w - 2 * r, color)
        fb.hline(x + r, y + h - 1, w - 2 * r, color)
        fb.vline(x, y + r, h - 2 * r, color)
        fb.vline(x + w - 1, y + r, h - 2 * r, color)
        if r == 0:
            return
        # Corner arcs (midpoint circle, one octant pair per corner).
        cx0, cx1, cy0, cy1 = x + r, x + w - 1 - r, y + r, y + h - 1 - r
        px, py, err = r, 0, 1 - r
        while px >= py:
            for ax, ay in ((px, py), (py, px)):
                fb.pixel(cx1 + ax, cy0 - ay, color)
                fb.pixel(cx0 - ax, cy0 - ay, color)
                fb.pixel(cx1 + ax, cy1 + ay, color)
                fb.pixel(cx0 - ax, cy1 + ay, color)
            py += 1
            if err < 0:
                err += 2 * py + 1
            else:
                px -= 1
                err += 2 * (py - px) + 1

    # --- text with integer scaling (framebuf font is fixed 8x8) --------------
    def text(self, s, x, y, color=BLACK, scale=1):
        # Simulator framebuffers expose a native scaled-text path for crisp text.
        if hasattr(self.fb, "text_scaled"):
            self.fb.text_scaled(s, x, y, color, scale)
            return
        if scale <= 1:
            self.fb.text(s, x, y, color)
            return
        # Render each glyph to a temp mono buffer, then blow it up.
        gw, gh = 8, 8
        tmp = bytearray(gw * gh // 8)
        tfb = framebuf.FrameBuffer(tmp, gw, gh, framebuf.MONO_HLSB)
        cx = x
        fr = self.fb.fill_rect
        px = tfb.pixel
        for ch in s:
            tfb.fill(0)
            tfb.text(ch, 0, 0, 1)
            for yy in range(gh):
                ry = y + yy * scale
                xx = 0
                while xx < gw:
                    if px(xx, yy):
                        # Coalesce a horizontal run of set pixels into one
                        # fill_rect instead of one call per pixel.
                        run = 1
                        while xx + run < gw and px(xx + run, yy):
                            run += 1
                        fr(cx + xx * scale, ry, run * scale, scale, color)
                        xx += run
                    else:
                        xx += 1
            cx += gw * scale

    def text_width(self, s, scale=1):
        return len(s) * 8 * scale

    def text_centered(self, s, cx, y, color=BLACK, scale=1):
        self.text(s, cx - self.text_width(s, scale) // 2, y, color, scale)

    # --- panel refresh -------------------------------------------------------
    def refresh(self, mode=FULL, x=0, y=0, w=None, h=None):
        """Push the framebuffer to the panel.

        FULL flashes (black -> white -> redraw) and removes all ghosting. Every
        other mode is a flash-free differential update of the given region.
        After `deghost_every` of those a full refresh is due (see deghost_due);
        after `deghost_max` the next partial update is promoted to FULL.
        """
        if mode == FULL:
            self._full()
            return
        w = self.width if w is None else w
        h = self.height if h is None else h
        self._partial([(x, y, w, h)], mode)

    def refresh_batch(self, regions):
        """Push several regions [(mode, x, y, w, h)] in one panel update.

        All regions go out in a single power cycle / waveform, so they change
        simultaneously. Returns True (kept for callers that expect a flag).
        """
        if any(r[0] == FULL for r in regions):
            self._full()
        elif regions:
            mode = FAST if all(r[0] == FAST for r in regions) else PARTIAL
            self._partial([r[1:] for r in regions], mode)
        return True

    def _full(self):
        self.backend.full(self.buffer)
        self.partial_count = 0

    @property
    def deghost_due(self):
        """True when enough partial updates piled up that a full refresh
        should run at the next quiet moment (the App does it when idle)."""
        return self.partial_count >= self.deghost_every

    def _partial(self, rects, mode):
        if self.partial_count >= self.deghost_max:
            self._full()
        elif self.backend.update(self.buffer, rects, mode):
            self.partial_count += 1

    def clear(self):
        """Drive the physical panel to clean white (framebuffer untouched).

        Not needed before refresh(FULL): a full refresh already starts with a
        black -> white cycle.
        """
        self.backend.clear()
        self.partial_count = 0

    def repair(self, cycles=4, delay=50):
        """Run the panel screen-repair sweep (see _Backend.repair).

        Returns True if the hardware repair routine ran, False otherwise.
        """
        self.partial_count = 0
        return self.backend.repair(cycles, delay)

    def power_off(self):
        self.backend.power_off()
