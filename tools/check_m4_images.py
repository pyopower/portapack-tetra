#!/usr/bin/env python3
"""The M0's LZ4 routine (unlz4) writes some bytes past the end of an M4 image: it goes on after the last literals and
takes the frame's end mark for a match. Past the 40 KiB of the M4's code RAM that is a hard fault at
start, and the linker cannot see it. Usage: check_m4_images.py firmware.bin; exit 1 when one does not fit."""
import struct
import sys

LIMIT = 40960


def written(d, s, end):
    out = 0
    while True:
        t = d[s]; s += 1
        n = t >> 4
        if n == 15:
            while True:
                x = d[s]; s += 1; n += x
                if x != 255: break
        s += n + 2; out += n
        n = t & 15
        if n == 15:
            while True:
                x = d[s]; s += 1; n += x
                if x != 255: break
        out += n + 4
        if s >= end: return out


d = open(sys.argv[1], 'rb').read()
bad = found = 0
for tag in (b'PTDV', b'PTDM', b'PTDT') if len(sys.argv) < 3 else [a.encode() for a in sys.argv[2:]]:
    i = d.find(tag)
    while i >= 0:
        n, block = struct.unpack('<II', d[i + 4:i + 12])
        if i % 4 == 0 and 0 < block < n < 70000 and n - block < 16:
            w = written(d, i + 12, i + 12 + block)   # chunk_t: tag, length, compressed_data_size (the block's), data
            print('%s: writes %d of %d bytes%s' % (tag.decode(), w, LIMIT, '' if w <= LIMIT else '  DOES NOT FIT'))
            bad += w > LIMIT; found += 1
        i = d.find(tag, i + 4)
sys.exit(1 if bad or not found else 0)
