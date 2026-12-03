# icons.py - line icon set drawn with framebuf primitives.
#
# Pure black strokes on white (plus at most one light accent): the panel shows
# only ~5 gray levels, so shaded icons look muddy; bold line icons stay crisp.
# Each icon fills a `size` x `size` box at (x, y) and is drawn in `color`.
# Add an icon by writing _<name>(disp, x, y, s, c) and listing it in _ICONS.
import math

from lib.ui import theme


# --------------------------------------------------------------------------- #
# Drawing helpers
# --------------------------------------------------------------------------- #
def _stroke(s):
    return max(3, s // 14)


def _disc(disp, cx, cy, r, color):
    """Filled circle via horizontal spans."""
    r2 = r * r
    for dy in range(-r, r + 1):
        dx = int((r2 - dy * dy) ** 0.5)
        disp.hline(cx - dx, cy + dy, 2 * dx + 1, color)


def _ring(disp, cx, cy, r, thick, color):
    """Filled annulus (outer disc minus inner disc) drawn span-wise."""
    ro2 = r * r
    ri = r - thick
    ri2 = ri * ri
    for dy in range(-r, r + 1):
        ox = int((ro2 - dy * dy) ** 0.5) if dy * dy <= ro2 else 0
        if dy * dy < ri2:
            ix = int((ri2 - dy * dy) ** 0.5)
            disp.hline(cx - ox, cy + dy, ox - ix + 1, color)
            disp.hline(cx + ix, cy + dy, ox - ix + 1, color)
        else:
            disp.hline(cx - ox, cy + dy, 2 * ox + 1, color)


def _arc(disp, cx, cy, r, thick, a0, a1, color):
    """Annulus segment between angles a0..a1 (degrees, 0 = right, CCW up)."""
    ro2, ri2 = r * r, (r - thick) * (r - thick)
    for dy in range(-r, r + 1):
        run = None
        for dx in range(-r, r + 2):
            d2 = dx * dx + dy * dy
            on = False
            if dx <= r and ri2 <= d2 <= ro2:
                a = math.degrees(math.atan2(-dy, dx)) % 360
                on = (a0 <= a <= a1) if a0 <= a1 else (a >= a0 or a <= a1)
            if on and run is None:
                run = dx
            elif not on and run is not None:
                disp.hline(cx + run, cy + dy, dx - run, color)
                run = None


def _fill_poly(disp, pts, color):
    """Scanline polygon fill for an arbitrary closed polygon."""
    ys = [p[1] for p in pts]
    n = len(pts)
    for y in range(min(ys), max(ys) + 1):
        xs = []
        for i in range(n):
            x1, y1 = pts[i]
            x2, y2 = pts[(i + 1) % n]
            if (y1 <= y < y2) or (y2 <= y < y1):
                xs.append(int(x1 + (y - y1) * (x2 - x1) / (y2 - y1)))
        xs.sort()
        for i in range(0, len(xs) - 1, 2):
            disp.hline(xs[i], y, xs[i + 1] - xs[i] + 1, color)


def _line(disp, x1, y1, x2, y2, t, color):
    """Thick line (square brush)."""
    h = t // 2
    for oy in range(-h, t - h):
        for ox in range(-h, t - h):
            disp.line(x1 + ox, y1 + oy, x2 + ox, y2 + oy, color)


def _frame(disp, x, y, w, h, t, color, r=6):
    disp.rounded_rect(x, y, w, h, color, r=r, thick=t)


# --------------------------------------------------------------------------- #
# Icons
# --------------------------------------------------------------------------- #
def _wifi(disp, x, y, s, c):
    t = _stroke(s)
    cx, cy = x + s // 2, y + int(s * 0.85)
    for k in (0.80, 0.56, 0.32):
        _arc(disp, cx, cy, int(s * k * 0.62), t, 45, 135, c)
    _disc(disp, cx, cy - t // 2, max(3, t), c)


def _calendar(disp, x, y, s, c):
    t = _stroke(s)
    top = y + s // 8
    _frame(disp, x + t, top, s - 2 * t, s - s // 8 - t, t, c, r=s // 10)
    disp.fill_rect(x + t, top, s - 2 * t, s // 5, c)
    for rx in (x + s // 3, x + 2 * s // 3):
        disp.fill_rect(rx - t // 2, y, t, s // 5, c)
    d = max(3, s // 12)
    for r in range(2):
        for k in range(3):
            disp.fill_rect(x + s // 4 + k * (s // 4) - d // 2,
                           top + s // 5 + s // 7 + r * (s // 5), d, d, c)


def _bolt(disp, x, y, s, c):
    _fill_poly(disp, [
        (x + int(s * 0.58), y + int(s * 0.04)),
        (x + int(s * 0.20), y + int(s * 0.58)),
        (x + int(s * 0.46), y + int(s * 0.58)),
        (x + int(s * 0.38), y + int(s * 0.96)),
        (x + int(s * 0.80), y + int(s * 0.40)),
        (x + int(s * 0.54), y + int(s * 0.40)),
        (x + int(s * 0.66), y + int(s * 0.04)),
    ], c)


def _store(disp, x, y, s, c):
    # Shopping bag: body outline + handle arc.
    t = _stroke(s)
    by = y + int(s * 0.32)
    _frame(disp, x + s // 8, by, s - s // 4, s - (by - y) - t, t, c, r=s // 12)
    _arc(disp, x + s // 2, by, int(s * 0.22), t, 0, 180, c)


def _update(disp, x, y, s, c):
    # Circular arrow.
    t = _stroke(s)
    cx, cy, r = x + s // 2, y + s // 2, int(s * 0.38)
    _arc(disp, cx, cy, r, t, 120, 60, c)  # 300 deg, open at the top
    ax, ay = cx + int(r * 0.5), cy - int(r * 0.866) + t // 2
    a = max(6, s // 6)
    _fill_poly(disp, [(ax + a // 2, ay - a), (ax - a, ay), (ax + a // 2, ay + a)], c)


def _help(disp, x, y, s, c):
    t = _stroke(s)
    cx, cy = x + s // 2, y + s // 2
    _ring(disp, cx, cy, s // 2 - 1, t, c)
    sc = max(2, s // 12)
    disp.text("?", cx - 4 * sc, cy - 4 * sc, c, sc)


def _star(disp, x, y, s, c):
    cx, cy, ro = x + s // 2, y + s // 2 + s // 20, s // 2
    pts = []
    for k in range(10):
        ang = -math.pi / 2 + k * math.pi / 5
        r = ro if k % 2 == 0 else int(ro * 0.42)
        pts.append((int(cx + r * math.cos(ang)), int(cy + r * math.sin(ang))))
    _fill_poly(disp, pts, c)


def _gear(disp, x, y, s, c):
    t = _stroke(s)
    cx, cy = x + s // 2, y + s // 2
    r = int(s * 0.30)
    tw = max(6, s // 6)
    for k in range(8):
        ang = k * math.pi / 4
        tx = int(cx + (r + tw // 2) * math.cos(ang)) - tw // 2
        ty = int(cy + (r + tw // 2) * math.sin(ang)) - tw // 2
        disp.fill_rect(tx, ty, tw, tw, c)
    _ring(disp, cx, cy, r + 1, t + 2, c)
    _ring(disp, cx, cy, max(4, s // 9), t, c)


def _app(disp, x, y, s, c):
    t = _stroke(s)
    q = (s - 3 * t) // 2
    for dx in (0, 1):
        for dy in (0, 1):
            _frame(disp, x + t // 2 + dx * (q + 2 * t), y + t // 2 + dy * (q + 2 * t),
                   q, q, t, c, r=s // 10)


_ICONS = {
    "wifi": _wifi,
    "calendar": _calendar,
    "bolt": _bolt,
    "store": _store,
    "update": _update,
    "star": _star,
    "gear": _gear,
    "help": _help,
    "app": _app,
}


def names():
    return tuple(_ICONS.keys())


def draw(disp, name, x, y, size, color=theme.FG):
    _ICONS.get(name, _app)(disp, x, y, size, color)
