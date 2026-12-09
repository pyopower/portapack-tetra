#!/bin/bash
# Prepares the Mayhem submodule for the TETRA images and configures the build:
#   applies patches/mayhem-*.patch (idempotent) and runs cmake with the official ARM toolchain.
# Then: cd mayhem/build && PATH=$TC:$PATH ninja firmware   (or tools/fw_build_tetra.sh for the dedicated firmware)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TC=$ROOT/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin
for p in "$ROOT"/firmware-dv/patches/mayhem-*.patch; do
  git -C "$ROOT/mayhem" apply --check "$p" 2>/dev/null && git -C "$ROOT/mayhem" apply "$p" || echo "ya aplicado: $(basename "$p")"
done
# ACELP codebooks (ETSI data, not kept in this repository): generated from the mbelib-neo submodule
python3 "$ROOT/tools/tetra_lsp_bin.py" "$ROOT/firmware-dv/sdcard/TETRA/acelp_lsp.bin" \
  "$ROOT/firmware-dv/baseband/tetra_acelp_tables_ram.c" "$ROOT/firmware-dv/application/tetra_dv/tetra_lsp_flash.hpp"
# external apps live in firmware-dv/application and are linked into Mayhem's external/ folder
for app in tetra_dv; do
  ln -sfn ../../../../firmware-dv/application/$app "$ROOT/mayhem/firmware/application/external/$app"
done
# firmware dedicated to TETRA (cmake -DTETRA_FIRMWARE=ON, tools/fw_build_tetra.sh): built-in apps, outside the
# external .ld patterns
mkdir -p "$ROOT/mayhem/firmware/application/external_int"
ln -sfn ../../../../firmware-dv/application/tetra_dv "$ROOT/mayhem/firmware/application/external_int/tetra_dv"
ln -sfn ../external/sdusb "$ROOT/mayhem/firmware/application/external_int/sdusb"

mkdir -p "$ROOT/mayhem/build"
cd "$ROOT/mayhem/build"
PATH=$TC:$PATH cmake -G Ninja "$@" .. > cmake.log
echo "configurado; compila con: cd $ROOT/mayhem/build && PATH=$TC:\$PATH ninja firmware"
