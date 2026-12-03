"""Headless logic tests - no display/Tk required (Pillow still needed for the
framebuf import chain). Run with:  python tests/test_ui_logic.py
or:  python -m pytest tests/
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "src"))
sys.path.insert(0, os.path.join(ROOT, "sim"))

import mpcompat  # noqa: E402,F401  (MicroPython time.ticks_* on CPython)

from lib.ui.core import DOWN, UP, Event  # noqa: E402
from lib.ui.keyboard import BACK, ENTER, Keyboard  # noqa: E402
from lib.ui.widgets import Button, ListView  # noqa: E402


def test_keyboard_types_and_shifts():
    out = []
    kb = Keyboard(0, 0, 960, 300, on_key=out.append)
    # find the rect of letter 'a'
    rect = next(r for r, label, tok in kb.keys if tok == "a")
    cx, cy = rect[0] + 5, rect[1] + 5
    kb.handle(Event(DOWN, cx, cy))
    kb.handle(Event(UP, cx, cy))
    assert out == ["a"], out

    # toggle shift, then 'a' should produce 'A'
    sh = next(r for r, label, tok in kb.keys if tok == "shift")
    kb.handle(Event(DOWN, sh[0] + 5, sh[1] + 5))
    kb.handle(Event(UP, sh[0] + 5, sh[1] + 5))
    assert kb.shift is True
    rect = next(r for r, label, tok in kb.keys if tok == "a")
    kb.handle(Event(DOWN, rect[0] + 5, rect[1] + 5))
    kb.handle(Event(UP, rect[0] + 5, rect[1] + 5))
    assert out[-1] == "A", out
    assert kb.shift is False  # shift auto-releases after one char


def test_keyboard_backspace_and_enter_tokens():
    out = []
    kb = Keyboard(0, 0, 960, 300, on_key=out.append)
    back = next(r for r, label, tok in kb.keys if tok == "back")
    kb.handle(Event(DOWN, back[0] + 5, back[1] + 5))
    kb.handle(Event(UP, back[0] + 5, back[1] + 5))
    assert out[-1] == BACK
    ent = next(r for r, label, tok in kb.keys if tok == "enter")
    kb.handle(Event(DOWN, ent[0] + 5, ent[1] + 5))
    kb.handle(Event(UP, ent[0] + 5, ent[1] + 5))
    assert out[-1] == ENTER


def test_button_fires_only_on_release_inside():
    fired = []
    b = Button(10, 10, 200, 80, "Go", on_press=lambda: fired.append(1))
    b.handle(Event(DOWN, 50, 50))
    assert b.pressed
    b.handle(Event(UP, 50, 50))
    assert fired == [1]
    # press then release outside -> no fire
    b.handle(Event(DOWN, 50, 50))
    b.handle(Event(UP, 9000, 9000))
    assert fired == [1]


def test_listview_select_vs_scroll():
    picked = []
    items = list(range(20))
    lv = ListView(0, 0, 400, 200, items,
                  render_row=lambda *a: None, on_select=picked.append, row_h=50)
    # tap (no movement) on second row -> select index 1
    lv.handle(Event(DOWN, 10, 60))
    lv.handle(Event(UP, 10, 62))
    assert picked == [1], picked
    # drag up -> scrolls, no selection
    lv.handle(Event(DOWN, 10, 150))
    from lib.ui.core import MOVE
    lv.handle(Event(MOVE, 10, 50))
    lv.handle(Event(UP, 10, 50))
    assert lv.offset > 0
    assert picked == [1]


def _run_all():
    fns = [v for k, v in sorted(globals().items()) if k.startswith("test_")]
    for fn in fns:
        fn()
        print("PASS", fn.__name__)
    print("\nAll %d tests passed." % len(fns))


class _FakeEpd:
    """Records calls like the FastEPD-based `epd` firmware module."""
    MODE_AUTO, MODE_DU, MODE_GL, MODE_GC16 = 0, 1, 2, 3

    def __init__(self):
        self.calls = []

    def display(self, buf):
        self.calls.append(("full",))

    def update(self, buf, rects, mode):
        self.calls.append(("update", rects, mode))
        return (120, 1, 0, 0, 8, 8)


def _display_with_fake(every=3):
    from lib import display as d
    disp = d.Display()
    fake = _FakeEpd()
    disp.backend._epd, disp.backend.available, disp.backend.diff = fake, True, True
    disp.deghost_every = every
    return d, disp, fake


def test_display_partial_uses_differential_update():
    d, disp, fake = _display_with_fake()
    disp.refresh_batch([(d.PARTIAL, 0, 0, 10, 10), (d.ADD, 20, 20, 5, 5)])
    assert fake.calls == [("update", [(0, 0, 10, 10), (20, 20, 5, 5)], fake.MODE_AUTO)]
    disp.refresh(d.FAST, 1, 2, 3, 4)
    assert fake.calls[-1] == ("update", [(1, 2, 3, 4)], fake.MODE_DU)


def test_display_deghost_due_then_forced():
    d, disp, fake = _display_with_fake(every=3)
    disp.deghost_max = 5
    for _ in range(3):
        disp.refresh(d.PARTIAL, 0, 0, 10, 10)
    assert disp.deghost_due  # due, but the App decides when (idle)
    for _ in range(3):
        disp.refresh(d.PARTIAL, 0, 0, 10, 10)
    assert [c[0] for c in fake.calls] == ["update"] * 5 + ["full"]  # forced at max
    assert disp.partial_count == 0 and not disp.deghost_due
    disp.refresh(d.PARTIAL, 0, 0, 10, 10)
    disp.refresh(d.FULL)  # explicit full resets the counter too
    assert disp.partial_count == 0


if __name__ == "__main__":
    _run_all()
