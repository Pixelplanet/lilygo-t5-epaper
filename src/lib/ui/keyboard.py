# keyboard.py - on-screen touch keyboard widget.
from lib.ui import theme
from lib.ui.core import DOWN, UP, Widget

# Special key tokens
SHIFT, BACK, SYM, ABC, SPACE, ENTER = "shift", "back", "sym", "abc", "space", "enter"

# Each key: (label, token, weight)
_LETTERS = [
    [(c, c, 1) for c in "qwertyuiop"],
    [(c, c, 1) for c in "asdfghjkl"],
    [("Sh", SHIFT, 1.5)] + [(c, c, 1) for c in "zxcvbnm"] + [("<-", BACK, 1.5)],
    [("?123", SYM, 2), (" ", SPACE, 5), ("OK", ENTER, 2)],
]
_SYMBOLS = [
    [(c, c, 1) for c in "1234567890"],
    [(c, c, 1) for c in "-/:;()$&@\""],
    [("#+=", SYM, 1.5)] + [(c, c, 1) for c in ".,?!'"] + [("<-", BACK, 1.5)],
    [("ABC", ABC, 2), (" ", SPACE, 5), ("OK", ENTER, 2)],
]


KEY_SCALE = 3  # key label text scale (shrinks per key if the label doesn't fit)


class Keyboard(Widget):
    # Drawn in full on screen activation; afterwards only touched keys are
    # repainted (press feedback) via draw_region(). With the differential
    # firmware that drives just the changed pixels - no flash, no streaks.
    def __init__(self, x, y, w, h, on_key=None):
        super().__init__(x, y, w, h)
        self.on_key = on_key
        self.shift = False
        self.symbols = False
        self._pressed = None  # index of key currently held
        self._rebuild()

    def _layout(self):
        return _SYMBOLS if self.symbols else _LETTERS

    def _rebuild(self):
        """Compute pixel rects for every key."""
        self.keys = []  # list of (rect, label, token)
        rows = self._layout()
        n = len(rows)
        row_h = (self.h - (n + 1) * theme.KEY_GAP) // n
        ry = self.y + theme.KEY_GAP
        for row in rows:
            total_w = sum(k[2] for k in row)
            avail = self.w - (len(row) + 1) * theme.KEY_GAP
            rx = self.x + theme.KEY_GAP
            for label, token, weight in row:
                kw = int(avail * weight / total_w)
                disp_label = label.upper() if (self.shift and len(label) == 1
                                               and label.isalpha()) else label
                self.keys.append(((rx, ry, kw, row_h), disp_label, token))
                rx += kw + theme.KEY_GAP
            ry += row_h + theme.KEY_GAP

    def draw(self, disp):
        disp.fill_rect(self.x, self.y, self.w, self.h, theme.BG)
        disp.hline(self.x, self.y, self.w, theme.FG_MUTED)
        for i in range(len(self.keys)):
            self._draw_key(disp, i)

    def draw_region(self, disp, rect):
        """Repaint only the keys inside `rect` (already erased to BG)."""
        rx, ry, rw, rh = rect
        if ry <= self.y < ry + rh:
            disp.hline(self.x, self.y, self.w, theme.FG_MUTED)
        for i, (k, _, _) in enumerate(self.keys):
            if k[0] < rx + rw and rx < k[0] + k[2] and k[1] < ry + rh and ry < k[1] + k[3]:
                self._draw_key(disp, i)

    def _draw_key(self, disp, i):
        # White keys with a black outline; the held key turns mid gray (a cheap
        # flash-free white <-> gray change), an active Shift stays dark.
        (kx, ky, kw, kh), label, token = self.keys[i]
        if token == SHIFT and self.shift:
            face, txt = theme.ACCENT, theme.BG
        elif self._pressed == i:
            face, txt = theme.GRAY, theme.FG
        else:
            face, txt = theme.BG, theme.FG
        disp.rounded_rect(kx, ky, kw, kh, face, r=6, fill=True)
        disp.rounded_rect(kx, ky, kw, kh, theme.FG, r=6, thick=2)
        scale = KEY_SCALE
        while scale > 1 and len(label) * 8 * scale > kw - 8:
            scale -= 1
        tw = len(label) * 8 * scale
        disp.text(label, kx + (kw - tw) // 2, ky + (kh - 8 * scale) // 2, txt, scale)

    def _invalidate_key(self, i):
        if self.screen is not None and i is not None:
            self.screen.mark_dirty(*self.keys[i][0])

    def _key_at(self, ev):
        for i, (rect, _, _) in enumerate(self.keys):
            kx, ky, kw, kh = rect
            if kx <= ev.x < kx + kw and ky <= ev.y < ky + kh:
                return i
        return None

    def handle(self, ev):
        # Press feedback: the held key is shown inverted. Only that key's rect
        # is repainted, and the differential panel update drives only its
        # pixels (no flash, no streaks).
        if ev.type == DOWN:
            i = self._key_at(ev)
            if i is not None:
                self._pressed = i
                self._invalidate_key(i)
                return True
        elif ev.type == UP:
            if self._pressed is not None:
                i, self._pressed = self._pressed, None
                self._invalidate_key(i)
                _, _, token = self.keys[i]
                self._emit(token)
                return True
        return False

    def _full_redraw(self):
        """Repaint the keyboard after the key labels changed (shift / symbols).

        With the differential firmware this is a flash-free partial update of
        just the changed labels. Older firmware streaks on large partial
        updates, so there it falls back to a clean FULL refresh.
        """
        app = getattr(self.screen, "app", None) if self.screen else None
        diff = app is not None and getattr(app.display.backend, "diff", False)
        if app is not None and app._next is None and not diff:
            app.refresh_now()
        else:
            self.invalidate()

    def _emit(self, token):
        if token == SHIFT:
            self.shift = not self.shift
            self._rebuild()
            self._full_redraw()  # labels/active state changed
            return
        if token in (SYM, ABC):
            self.symbols = not self.symbols
            self._rebuild()
            self._full_redraw()  # whole layout changed
            return
        if token == SPACE:
            char = " "
        elif token in (BACK, ENTER):
            char = token
        else:
            char = token.upper() if self.shift else token
            if self.shift and len(char) == 1:
                self.shift = False
                self._rebuild()
                self._full_redraw()  # shift auto-released
        if self.on_key:
            self.on_key(char)
