#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 M17Forge contributors
"""TETRA voice: ETSI's speech codebooks, from the archive you download from ETSI, into a firmware you build or download.
(M17Forge's tool, with the PortaPack firmware's checksum.)

The speech decoder needs two tables that exist only in the archive attached to EN 300 395-2. They
are ETSI's: they are not in this repository, nor in any image it publishes, and a file this tool writes is for your own
radio, not to pass on. Read ETSI's terms on its site before downloading:

    https://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.03_60/en_30039502v010303p0.zip

    tools/tetra_tables.py en_30039502v010303p0.zip -o tetra_tables.bin             the tables alone
    tools/tetra_tables.py en_30039502v010303p0.zip --image in.bin -o out.bin       an image with room for them, filled in

Only the tables' numbers are read, no ETSI code. The layout is in
firmware-dv/application/tetra_dv/tetra_tables_room.hpp.
"""
import argparse
import hashlib
import io
import re
import struct
import sys
import zipfile
import zlib

# The archives whose tables are known to be the right ones (both hold the same)
KNOWN = {
    "1fe18c4773c8ccb52ef23ca5b4a0b0841b38d54ddd5d9c7d86eb8b060f132f39": "V1.3.1",
    "06fa7611fc92d46a2c0fb173aa3e007dc80a0c3f03b94eb8ed181c9b7e5f3034": "V1.3.3",
}
MAGIC, VERSION = 0x54545443, 1
TABLES = (("C-CODE/CLSP_334.TAB", "dico1_clsp", 256 * 3), ("C-CODE/CLSP_334.TAB", "dico2_clsp", 512 * 3),
          ("C-CODE/CLSP_334.TAB", "dico3_clsp", 512 * 4), ("C-CODE/ENER_QUA.TAB", "t_qua_ener", 64 * 2))
BODY = 2 * sum(t[2] for t in TABLES)


class TablesError(Exception):
    pass


def parse(text, name, count):
    """The numbers of `static Word16 name[...] = { ... };`, each a literal or a product of two ("16231 * 2")"""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    m = re.search(r"\b" + name + r"\s*\[[^\]]*\]\s*=\s*\{(.*?)\}\s*;", text, flags=re.S)
    if not m:
        raise TablesError(f"{name} is not in the archive")
    out = []
    for e in filter(None, (e.strip() for e in m.group(1).split(","))):
        p = re.fullmatch(r"(-?\d+)(?:\s*\*\s*(\d+))?", e)
        if not p:
            raise TablesError(f"{name}: {e!r} is not a number")
        out.append(int(p.group(1)) * int(p.group(2) or 1))
    if len(out) != count or min(out) < -32768 or max(out) > 32767:
        raise TablesError(f"{name}: not {count} 16-bit numbers")
    return out


def from_archive(data):
    """The block tetra_tables_room.hpp describes, from ETSI's .zip"""
    sha = hashlib.sha256(data).hexdigest()
    if sha not in KNOWN:
        raise TablesError("not one of ETSI's EN 300 395-2 archives this tool knows (V1.3.1, V1.3.3)")
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        body = b"".join(struct.pack(f"<{n}h", *parse(z.read(member).decode("ascii"), name, n))
                        for member, name, n in TABLES)
    return struct.pack("<4I", MAGIC, VERSION, len(body), zlib.crc32(body)) + body


def room(image):
    """Where an image keeps room for the tables: their header with an unset CRC and erased bytes, or tables already"""
    head, found = struct.pack("<3I", MAGIC, VERSION, BODY), []
    at = image.find(head)
    while at >= 0:
        body = image[at + 16:at + 16 + BODY]
        crc = struct.unpack_from("<I", image, at + 12)[0] if at + 16 <= len(image) else 0
        if at % 4 == 0 and len(body) == BODY and (body == b"\xff" * BODY or crc == zlib.crc32(body)):
            found.append(at)
        at = image.find(head, at + 1)
    if len(found) != 1:
        raise TablesError("the image has no room for TETRA tables (Mayhem, or a version before v0.3.1)" if not found else "more than one place")
    return found[0]


def merge(image, block):
    at = room(image)
    out = image[:at] + block + image[at + len(block):-4]
    # the last word makes them all add up to 0 (Mayhem's Flash Utility checks it)
    return out + struct.pack("<I", -sum(struct.unpack(f"<{len(out) // 4}I", out)) & 0xFFFFFFFF)


def self_test():
    body = bytes(range(256)) * 35
    assert len(body) == BODY
    block = struct.pack("<4I", MAGIC, VERSION, BODY, zlib.crc32(body)) + body
    empty = struct.pack("<4I", MAGIC, VERSION, BODY, 0xFFFFFFFF) + b"\xff" * BODY
    img = b"\x11" * 400 + empty + b"\x22" * 100
    out = merge(img, block)
    assert out[:-4] == b"\x11" * 400 + block + b"\x22" * 96 and sum(struct.unpack(f"<{len(out) // 4}I", out)) & 0xFFFFFFFF == 0 and merge(out, block) == out
    for bad in (b"\x11" * 400, img + empty, b"\x11" * 400 + empty[:-1]):
        try:
            merge(bad, block)
        except TablesError:
            continue
        raise AssertionError("merged into an image without one place for them")
    assert parse("static Word16 t[4] = { 1, -2, /* 9, */ 3 * 2,\n 4 };", "t", 4) == [1, -2, 6, 4]
    try:
        from_archive(b"not a zip")
    except TablesError:
        print("self test ok")
        return
    raise AssertionError("took an unknown archive")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("archive", nargs="?", help="en_30039502v010303p0.zip or en_30039502v010301p0.zip, from ETSI")
    ap.add_argument("--image", help="a built image to fill the tables into")
    ap.add_argument("-o", "--output")
    ap.add_argument("--check-empty", metavar="BIN", help="fails unless the firmware has room for the tables and none in it")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        self_test()
        return 0
    if a.check_empty:
        with open(a.check_empty, "rb") as f:
            image = f.read()
        try:
            at = room(image)
        except TablesError as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
        if image[at + 16:at + 16 + BODY] != b"\xff" * BODY:
            print("error: the tables are in it: not to be published", file=sys.stderr)
            return 1
        print("no ETSI tables in it")
        return 0
    if not a.archive or not a.output:
        ap.error("needs the archive and -o")
    try:
        with open(a.archive, "rb") as f:
            block = from_archive(f.read())
        if a.image:
            with open(a.image, "rb") as f:
                block = merge(f.read(), block)
        with open(a.output, "wb") as f:
            f.write(block)
    except (OSError, TablesError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    print(f"wrote {a.output}: {len(block)} bytes. ETSI's tables: for your own radio, not to pass on")
    return 0


if __name__ == "__main__":
    sys.exit(main())
