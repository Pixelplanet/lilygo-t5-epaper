#!/usr/bin/env bash
# build_epd_firmware.sh - Build custom MicroPython firmware for the LilyGo
# T5 4.7" Plus V2.4 (ESP32-S3) with the native `epd` C module (FastEPD-based).
#
#   bash build_epd_firmware.sh [deps|stage|build|all]
#
#   deps   - clone MicroPython v1.28.0 (+submodules) and build mpy-cross (slow, run once)
#   stage  - copy the usermod + pinned FastEPD sources into the build tree
#   build  - run the esp32 firmware build
#   all    - stage + build   (default)
#
# Easiest on Windows: run it in the official ESP-IDF container (see
# firmware/docker_build.sh). It also works in WSL/Linux with ESP-IDF v5.5.1
# installed (IDF_EXPORT). The build tree lives outside the workspace because
# the Windows workspace path has a space in it, which breaks cmake/make.
set -euo pipefail

MPVER="v1.28.0"
BOARD="ESP32_GENERIC_S3"
VARIANT="SPIRAM_OCT"
# FastEPD 2.2.0, pinned by commit (tag 2.2.0).
FASTEPD_REPO="https://github.com/bitbank2/FastEPD.git"
FASTEPD_COMMIT="7c89ff0e70a5338c060bdf7f52140f852bc6b375"

WS="${WS:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
MPBUILD="${MPBUILD:-$HOME/mpbuild}"
MP="$MPBUILD/micropython"
FASTEPD="$MPBUILD/FastEPD"
USERCMOD_SRC="$WS/firmware/usercmod/epd"
USERCMOD_DST="$MPBUILD/usercmod/epd"
IDF_EXPORT="${IDF_EXPORT:-$HOME/esp/esp-idf/export.sh}"

OUT_BIN="$MP/ports/esp32/build-${BOARD}-${VARIANT}/firmware.bin"
WS_OUT="$WS/firmware/firmware-epd.bin"

log() { echo -e "\n=== $* ==="; }

source_idf() {
    # The espressif/idf container already has the environment exported.
    if ! command -v idf.py >/dev/null 2>&1; then
        # shellcheck disable=SC1090
        source "$IDF_EXPORT"
    fi
}

do_deps() {
    source_idf
    mkdir -p "$MPBUILD"
    if [ ! -d "$MP/.git" ]; then
        log "Cloning MicroPython $MPVER"
        git clone --depth 1 --branch "$MPVER" https://github.com/micropython/micropython.git "$MP"
    fi
    log "Building mpy-cross"
    make -C "$MP/mpy-cross" -j"$(nproc)"
    log "Fetching esp32 port submodules"
    make -C "$MP/ports/esp32" BOARD="$BOARD" BOARD_VARIANT="$VARIANT" submodules
}

fetch_fastepd() {
    if [ ! -d "$FASTEPD/.git" ]; then
        log "Cloning FastEPD"
        git clone "$FASTEPD_REPO" "$FASTEPD"
    fi
    if [ "$(git -C "$FASTEPD" rev-parse HEAD)" != "$FASTEPD_COMMIT" ]; then
        git -C "$FASTEPD" fetch --tags origin
        git -C "$FASTEPD" checkout -q "$FASTEPD_COMMIT"
    fi
}

do_stage() {
    fetch_fastepd
    log "Staging usermod + FastEPD sources into $USERCMOD_DST"
    rm -rf "$USERCMOD_DST"
    mkdir -p "$USERCMOD_DST/fastepd"
    cp "$USERCMOD_SRC"/modepd.c "$USERCMOD_SRC"/epd_v24.cpp "$USERCMOD_SRC"/epd_v24.h \
       "$USERCMOD_SRC"/micropython.cmake "$USERCMOD_DST/"
    cp "$FASTEPD"/src/*.cpp "$FASTEPD"/src/*.h "$FASTEPD"/src/*.inl "$USERCMOD_DST/fastepd/"

    # FastEPD needs esp_lcd; the usermod cannot add IDF components itself (see
    # micropython.cmake), so add it to the port's IDF_COMPONENTS list.
    COMMON="$MP/ports/esp32/esp32_common.cmake"
    if ! grep -qE '^\s*esp_lcd\b' "$COMMON"; then
        sed -i '/^list(APPEND IDF_COMPONENTS$/a\    esp_lcd' "$COMMON"
        echo "Patched esp32_common.cmake: added esp_lcd to IDF_COMPONENTS"
    fi
    ls -R "$USERCMOD_DST"
}

do_build() {
    source_idf
    log "Building firmware ($BOARD / $VARIANT)"
    make -C "$MP/ports/esp32" \
        BOARD="$BOARD" BOARD_VARIANT="$VARIANT" \
        USER_C_MODULES="$USERCMOD_DST/micropython.cmake" \
        -j"$(nproc)"
    if [ -f "$OUT_BIN" ]; then
        cp "$OUT_BIN" "$WS_OUT"
        log "Firmware copied to: $WS_OUT"
        ls -l "$WS_OUT"
    else
        echo "!! firmware.bin not found at $OUT_BIN" >&2
        exit 1
    fi
}

case "${1:-all}" in
    deps)  do_deps ;;
    stage) do_stage ;;
    build) do_build ;;
    all)   do_stage; do_build ;;
    *) echo "usage: $0 [deps|stage|build|all]"; exit 2 ;;
esac

log "DONE"
