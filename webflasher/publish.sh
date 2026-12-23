#!/bin/bash
# Publish the web flasher on GitHub Pages (branch gh-pages, served at https://<owner>.github.io/portapack-tetra/;
# Web Serial needs HTTPS).
#   webflasher/publish.sh NAME "notas" "notes" [stable] [file.bin]   (default file: the last tools/fw_build_tetra.sh build)
#   webflasher/publish.sh --page                                     (only the page)
# The newest version goes first in versions.json. Pass DEST=folder to write a local copy instead of pushing.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
PUSH=
if [ -z "$DEST" ]; then
  DEST=$(mktemp -d); PUSH=1
  trap 'git -C "$ROOT" worktree remove --force "$DEST" 2>/dev/null; rm -rf "$DEST"' EXIT
  rmdir "$DEST"
  if git -C "$ROOT" fetch -q origin gh-pages 2>/dev/null; then
    git -C "$ROOT" worktree add -q -B gh-pages "$DEST" origin/gh-pages
  else
    git -C "$ROOT" worktree add -q --detach "$DEST"
    git -C "$DEST" checkout -q --orphan gh-pages
    git -C "$DEST" rm -rqf .
  fi
fi
mkdir -p "$DEST/fw"
install -m 644 "$HERE/index.html" "$HERE/tables.js" "$DEST/"
touch "$DEST/.nojekyll"
MSG="flasher: page"
if [ "$1" != "--page" ]; then
  NAME=$1; NOTES=$2; NOTES_EN=$3; STABLE=${4:-}; BIN=${5:-$ROOT/mayhem/build-tetra/firmware/portapack-mayhem-firmware.bin}
  [ -n "$NAME" ] && [ -n "$NOTES" ] && [ -n "$NOTES_EN" ] || { echo "uso: publish.sh NAME \"notas\" \"notes\" [stable] [file.bin]"; exit 1; }
  [ "$(stat -c %s "$BIN")" = 1048576 ] || { echo "$BIN no mide 1 MB"; exit 1; }
  python3 "$ROOT/tools/tetra_tables.py" --check-empty "$BIN"   # ETSI's tables must not be published
  install -m 644 "$BIN" "$DEST/fw/$NAME.bin"
  COMMIT=$(git -C "$ROOT" rev-parse --short HEAD)
  python3 - "$DEST" "$NAME" "$NOTES" "$NOTES_EN" "$STABLE" "$COMMIT" <<'PY'
import json, sys, os, hashlib, datetime
dest, name, notes, notes_en, stable, commit = sys.argv[1:7]
p = os.path.join(dest, "versions.json")
v = json.load(open(p)) if os.path.exists(p) else []
v = [x for x in v if x["name"] != name]
data = open(os.path.join(dest, "fw", name + ".bin"), "rb").read()
v.insert(0, {"name": name, "file": name + ".bin", "date": datetime.date.today().isoformat(), "commit": commit,
             "stable": stable == "stable", "notes": notes, "notes_en": notes_en, "size": len(data),
             "sha256": hashlib.sha256(data).hexdigest()})
json.dump(v, open(p, "w"), ensure_ascii=False, indent=1)
print("publicado", name, "->", len(v), "versiones")
PY
  MSG="flasher: $NAME"
fi
if [ -n "$PUSH" ]; then
  git -C "$DEST" add -A
  git -C "$DEST" commit -qm "$MSG" && git -C "$DEST" push -q origin gh-pages
  echo "subido a gh-pages"
fi
