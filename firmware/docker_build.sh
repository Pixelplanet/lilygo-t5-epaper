#!/usr/bin/env bash
# docker_build.sh - build the firmware inside the official ESP-IDF container.
#
#   bash firmware/docker_build.sh [deps|stage|build|all]
#
# The MicroPython/FastEPD build tree lives in the named Docker volume
# `lilygo-mpbuild` (fast, survives between runs). The result is written to
# firmware/firmware-epd.bin in this repo. Run `deps` once first.
set -euo pipefail
IDF_IMAGE="espressif/idf:v5.5.1"
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && (pwd -W 2>/dev/null || pwd))"  # pwd -W: Windows path for Docker Desktop
MSYS_NO_PATHCONV=1 docker run --rm \
    -v "$REPO:/project" \
    -v lilygo-mpbuild:/build \
    -e MPBUILD=/build -e WS=/project \
    -e HOME=/tmp \
    "$IDF_IMAGE" \
    bash -c 'git config --global --add safe.directory "*" && bash /project/firmware/build_epd_firmware.sh "$@"' _ "${1:-all}"
