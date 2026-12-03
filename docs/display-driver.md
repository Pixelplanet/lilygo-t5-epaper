# E-paper driver: fast, ghost-free refreshes (FastEPD + differential waveforms)

This describes the native `epd` module in the custom firmware
(`firmware/firmware-epd.bin`) for the **LilyGo T5 4.7" Plus V2.4** (ESP32-S3,
raw 8-bit parallel ED047TC1 panel, 74HCT4094 control shift register). The
earlier firmware wrapped LilyGo's legacy `LilyGo-EPD47` driver; this one is
built on **FastEPD 2.2.0**, and our own waveform engine runs on top of it.

| | old (LilyGo-EPD47) | new |
|---|---|---|
| Small text / widget update | 0.3–1.7 s, region flashes when it has to erase | **~0.1–0.25 s**, no flash |
| Gray text onto white | n/a (additive only) | **~0.1 s** |
| Full refresh | ~1 s, plus a separate clear (2 flashes) | ~1.3 s, one black → white → image cycle |
| Ghosting | streaks at region edges, needed manual repair | changed pixels driven both ways, de-ghost every 15 partial updates |
| HV rails when idle | `PWR_EN` left on | shift register zeroed after every update |

Sources: [`firmware/usercmod/epd/`](../firmware/usercmod/epd)
(`epd_v24.cpp` = driver, `modepd.c` = MicroPython binding).

## 1. Layers

```
src/lib/display.py      Display: framebuffer (GS4_HMSB, 960x540, 4 bpp), FULL vs
                        partial routing, de-ghost counter
src/lib/ui/core.py      dirty rects -> redraw in RAM -> ONE batched update per loop pass
---------------------------------------------------------------- epd module (C)
modepd.c                epd.update(), epd.display(), epd.config(), ...
epd_v24.cpp             front/back buffers, damage tracking, waveform LUTs,
                        V2.4 panel definition + power control
FastEPD 2.2.0           ESP32-S3 LCD i80 peripheral + DMA row transfer, panel
                        IO init, shift-register helpers
```

### FastEPD on the V2.4 board

FastEPD has no preset for this board. `BB_PANEL_LILYGO_T5PRO` is a different
board (PCA9555 + TPS65185), so don't use it. We register a custom panel
(`v24Def`) with the V2.4 pins: data `8,1,2,3,4,5,6,7`, CKV 38, STH 40, CKH 41,
shift register DATA 13 / CLK 12 / STR 0, and dummy D/C pin 46. These values
come from `vulnersCom/VulnCast`, a tested FastEPD port for the same board.
FastEPD handles bus init and row DMA (`bbepWriteRow`). Everything else is ours:

- **Power** (`V24EinkPower`): on = `PWR_EN` first, then FastEPD's LilyGo
  sequence (NEG, then POS rail). Off = FastEPD's sequence, then **the whole
  74HCT4094 is written to `0x00`**, CKV/STH low. LilyGo's and FastEPD's own
  power-off routines leave bit `0x20` (`PWR_EN`, which LilyGo's code calls
  `ep_scan_direction`) set, so the boost stage stays biased while idle. Every
  panel operation runs power on → drive → power off inside the driver, and
  `epd.shift_reg()` returns `0` when idle.
  Measured on V2.4: GT911 touch, the RTC and the battery divider keep working
  with the register zeroed.
- **Row control** (`V24RowControl`): FastEPD's LilyGo routine, but with direct
  GPIO register writes for the shift register. FastEPD's version uses
  `gpio_set_level()` about 50 times per row.

## 2. Front/back buffers and damage tracking

The driver keeps two 4 bpp buffers in PSRAM:

- `front`: what is physically on the panel.
- `back`: the next frame (FastEPD's `pCurrent`).

`epd.update(buf, rects)` copies the requested rects (or the whole frame) from
the MicroPython framebuffer into `back`. It then compares `back` with `front`
to get the bounding box of changed pixels and the set of (old → new)
transitions. If nothing changed, the panel is not even powered. Otherwise only
pixels with `old != new` get drive. Every other pixel gets neutral (`00`)
drive, so the rest of the screen is untouched. After the update, `front` is
set to `back`.

So the **Python framebuffer must always be exact**. `ui/core.py` therefore
erases and redraws every dirty rect in RAM. The old "additive" (`fast=True`)
shortcut is still accepted, but it no longer skips the erase.

## 3. Waveforms

The panel is driven in *frames*. In each frame every row is written once with a
2-bit code per pixel: `01` darken, `10` lighten, `00` neutral. On this board a
full frame takes about 28 ms, mostly the per-row LCD transaction overhead.

**Key hardware fact (measured).** A pixel keeps the voltage of its last row
write until the row is rewritten in the next frame. So a frame's drive strength
is set by the **frame period**, not by the gate-on (CKV) time. Shortening the
gate-on time did nothing, which is why the first binary-weighted gray attempt
produced bands in the wrong order. One frame moves a pixel about 1/5 of the
white↔black swing. Grays are therefore made by **counting frames**:

| frames of darken from white | result |
|---|---|
| 1 | light gray |
| 2 | mid gray |
| 3 | dark gray |
| 4 | near black |
| ≥ 5 | black |

That gives ~5–6 distinct shades. The UI palette maps onto it exactly:
`BLACK 0`, `DARK 4`, `GRAY 8`, `LIGHT 12`, `WHITE 15` → black / dark / mid /
light / white. Neighbouring 4 bpp values inside one group (e.g. 1–3) look the
same. 16-level photos are out of reach at this bus speed.

### Modes

| mode | used for | drive (changed pixels only) |
|---|---|---|
| `MODE_DU` (1-bit) | all-black/white changes (text, outlines) | target < 8: darken `du` (5) frames; else lighten `du + white_extra` (5+3) frames |
| `MODE_GL` (gray partial) | any change involving gray | black/white targets as in DU (saturating, exact). Gray targets move **relatively** by the darkness difference `dark(new) - dark(old)` frames |
| `MODE_AUTO` (default) | | DU if every changed pixel targets 0 or 15, else GL |
| full (`epd.display`) | screen transitions, de-ghost | whole panel: black sweep, white sweep, then gray frames from white |

All phases of an update overlap in one frame window, so mixed updates cost no
more than their slowest pixel. Updates always end with one neutral frame.

`white_extra` exists because lightening is the weaker direction. Without it, a
region flipped black/white many times keeps a gray residue. Relative gray moves
(e.g. a chart bar going from light to mid) can drift slightly. That is what the
periodic full refresh cleans up.

### Measured timings (V2.4, room temperature)

| update | ms |
|---|---|
| black text on white (DU) | ~230 |
| gray text onto white (GL) | ~90 |
| erase gray text (DU) | ~230 |
| large region black ↔ white + gray change (GL) | 310–345 |
| full refresh | ~1300 |

## 4. De-ghosting policy (Python)

`Display` (in `src/lib/display.py`) counts the flash-free partial updates that
actually changed pixels. After `config.DISPLAY_DEGHOST_EVERY` of them (default
15), the next one is promoted to a full refresh. This happens on top of the
full refresh that every screen transition (`App._activate`) does anyway.
`epd.repair(cycles)` does extra black↔white sweeps for heavily ghosted panels.

## 5. Python API (`epd` module)

```python
epd.init()                                  # idempotent
epd.display(buf)                            # full refresh, returns ms
epd.update(buf, rects=None, mode=epd.MODE_AUTO)
    # -> (ms, mode_used, x, y, w, h) of the changed box, or None if nothing changed
epd.clear(cycles=1) / epd.repair(cycles=4)  # sweeps -> white
epd.invalidate()                            # panel unknown: next update() is full
epd.power_on() / epd.power_off()            # manual HV control (normally not needed)
epd.pwr_en(on)                              # PWR_EN only (diagnostics)
epd.shift_reg()                             # 74HCT4094 byte, 0 when idle
epd.config(du=, gl_reset=, white_extra=, frame_us=, gray=)  # tuning, returns dict
epd.display_partial(...), epd.display_partial_many(...)    # legacy -> update()
```

`buf` is always the full-screen `framebuf.GS4_HMSB` buffer (upper nibble = left
pixel, 0 = black, 15 = white).

### Tuning a panel

Everything can be tuned at runtime, with no rebuild:

- `gray`: 16 frame counts (darken from white) per 4 bpp level, e.g.
  `epd.config(gray=[0,4,4,4,3,3,3,3,2,2,2,2,1,1,1,0])` (the default).
- `du`: frames for a full white → black swing (default 5).
- `white_extra`: extra lighten frames (default 3). Raise it if black/white
  toggles leave a gray residue.
- `gl_reset`: 0 = relative gray moves (default). N > 0 first seats gray targets
  at white for N frames (more exact, but slower and blinks).
- `frame_us`: minimum frame period. 0 = as fast as the bus allows. Longer
  frames mean stronger pulses, i.e. coarser steps.

The panel response depends on temperature. If grays look off in a cold or warm
room, re-check with a band test: 16 vertical bands `fill_rect(g*60, ..., g)`
after `epd.display()`.

## 6. Building and flashing

The build runs in the official ESP-IDF container. No local toolchain is needed,
only Docker:

```bash
bash firmware/docker_build.sh deps   # once: MicroPython v1.28.0 + submodules
bash firmware/docker_build.sh        # stage usermod + pinned FastEPD, build
```

FastEPD is pinned by commit in `firmware/build_epd_firmware.sh` (tag 2.2.0).
The output is written to `firmware/firmware-epd.bin`.

To flash **without erasing the filesystem** (Wi-Fi credentials, secrets and
apps are kept, provided the partition table is unchanged):

```bash
python -m mpremote connect COM4 bootloader      # MicroPython -> ROM download mode
python -m esptool --port COM3 --before no-reset --after watchdog-reset \
       write-flash 0 firmware/firmware-epd.bin  # ROM loader enumerates on its own COM port
```

The board runs MicroPython's TinyUSB CDC, so esptool's automatic DTR/RTS reset
into the bootloader does **not** work. It can even wedge the USB stack until
RST is pressed. Use `mpremote bootloader`, or hold BOOT and tap RST.

The new Python (`display.py`) still runs on the old firmware, through the
legacy `display_partial*` path, and old Python runs on the new firmware through
the same legacy calls.
