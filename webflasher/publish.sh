#!/bin/bash
# Publish a firmware in the web flasher (webflasher/index.html served from a web folder, over HTTPS:
# Web Serial needs a secure context).
#   DEST=/var/www/tetra-flasher publish.sh NAME "notes" [stable] [file.bin]   (default file: the last TETRA_FIRMWARE build)
#   DEST=/var/www/tetra-flasher publish.sh --page                             (only the page)
# The newest version goes first in versions.json. The ACELP tables (acelp_lsp.bin) are kept next to the firmwares.
set -e
[ -n "$DEST" ] || { echo "falta DEST (carpeta web del flasher)"; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)
sudo mkdir -p $DEST/fw
sudo install -m 644 "$HERE/index.html" $DEST/index.html
sudo install -m 644 "$HERE/../firmware-dv/sdcard/TETRA/acelp_lsp.bin" $DEST/fw/acelp_lsp.bin
[ "$1" = "--page" ] && { echo "página publicada"; exit 0; }
NAME=$1; NOTES=$2; STABLE=${3:-}; BIN=${4:-$HERE/../mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin}
[ -n "$NAME" ] && [ -n "$NOTES" ] || { echo "uso: publish.sh NAME \"notas\" [stable] [file.bin]"; exit 1; }
[ $(stat -c %s "$BIN") = 1048576 ] || { echo "$BIN no mide 1 MB"; exit 1; }
sudo install -m 644 "$BIN" $DEST/fw/$NAME.bin
COMMIT=$(git -C "$HERE" rev-parse --short HEAD)
sudo python3 - "$DEST" "$NAME" "$NOTES" "$STABLE" "$COMMIT" <<'PY'
import json, sys, os, hashlib, datetime
dest, name, notes, stable, commit = sys.argv[1:6]
p = os.path.join(dest, "versions.json")
v = json.load(open(p)) if os.path.exists(p) else []
v = [x for x in v if x["name"] != name]
data = open(os.path.join(dest, "fw", name + ".bin"), "rb").read()
v.insert(0, {"name": name, "file": name + ".bin", "date": datetime.date.today().isoformat(), "commit": commit,
             "stable": stable == "stable", "notes": notes, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
json.dump(v, open(p, "w"), ensure_ascii=False, indent=1)
os.chmod(p, 0o644)
print("publicado", name, "->", len(v), "versiones")
PY
