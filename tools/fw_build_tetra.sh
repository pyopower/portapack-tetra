#!/bin/bash
# Build the firmware dedicated to TETRA (TETRA_FIRMWARE=ON) in its own build folder: mayhem/build-tetra.
# Output: mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin (flash it whole; no external apps needed)
# Run firmware-dv/setup.sh once before (it applies the Mayhem patches and links the app).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
export VERSION_STRING=tetra-dv
export PATH=$ROOT/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin:$PATH
mkdir -p "$ROOT/mayhem/build-tetra"
cd "$ROOT/mayhem/build-tetra"
[ -f build.ninja ] || cmake -G Ninja -DTETRA_FIRMWARE=ON -DDV_TETRA_FLAGS="${DV_TETRA_FLAGS}" .. > cmake_fw.log 2>&1
cmake -DTETRA_FIRMWARE=ON -DDV_TETRA_FLAGS="${DV_TETRA_FLAGS}" .. > cmake_fw.log 2>&1
nice ninja -j"$(nproc)" ${1:-firmware} > fw_build.log 2>&1 || { grep -E "error|does not fit|FAILED|overflow" fw_build.log | head -20; exit 1; }
[ -n "$1" ] || python3 "$ROOT/tools/check_m4_images.py" firmware/portapack-mayhem-firmware.bin || { echo 'an M4 image does not fit: NOT to be flashed'; exit 1; }
# ETSI's speech tables are the user's to put in: no build has them (GitHub Actions publishes this file)
[ -n "$1" ] || python3 "$ROOT/tools/tetra_tables.py" --check-empty firmware/portapack-mayhem-firmware.bin
ls -la firmware/portapack-mayhem-firmware.bin
