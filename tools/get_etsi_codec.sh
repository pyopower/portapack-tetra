#!/bin/bash
# Downloads the ETSI reference C code of the TETRA speech codec (EN 300 395-2) into tetra-host/etsi/ and adapts
# it for 64-bit hosts (fixed-size Word16/Word32, round() renamed etsi_round(), the same changes tetra-kit makes).
# Only the host checks use it (tetra-host/speech_cmp, tetra_voice_host); the firmware does not.
# The code is copyright ETSI and is not redistributed here: read ETSI's terms of use before using it.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
URL=https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.01_60/en_30039502v010301p0.zip
DEST=$ROOT/tetra-host/etsi
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
curl -fsSL -o "$TMP/en.zip" "$URL"
unzip -q -o "$TMP/en.zip" 'C-CODE/*' -d "$TMP"
mkdir -p "$DEST"
for f in cdec_tet.c sub_cd.c tetra_op.c channel.h source.h arrays.tab const.tab; do
  tr -d '\r' < "$TMP/C-CODE/$(echo $f | tr a-z A-Z)" | sed -E 's/\bround\(/etsi_round(/g; s/(- )round\(\)/\1etsi_round()/' > "$DEST/$f"
done
sed -i -E 's/^typedef short Word16;/typedef int16_t Word16;/; s/^typedef long  Word32;/typedef int32_t Word32;/; s/^typedef int   Flag;/typedef int     Flag;/' "$DEST/source.h"
sed -i '0,/^typedef int16_t Word16;/s//#include <stdint.h>\n\ntypedef int16_t Word16;/' "$DEST/source.h"
echo "código de ETSI en $DEST"
