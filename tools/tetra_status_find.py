#!/usr/bin/env python3
"""Find the Tetra DV status struct (tetra_dv_status_t) in the M4 RAM through the USB shell: scans for its magic."""
import sys, re, time
sys.path.insert(0, __import__('os').path.dirname(__file__))
import ppsd
MAGIC = int(sys.argv[1], 16) if len(sys.argv) > 1 else 0x54445636
sh = ppsd.Shell()
t0 = time.time()
for a in range(0x10000000, 0x10018000, 4):
    r = sh.cmd("read_memory 0x%08x" % a, timeout=2).decode(errors='replace')
    m = re.search(r'\n([0-9a-f]+)\r?\n', r)
    if m and int(m.group(1), 16) == MAGIC:
        print("0x%08x" % a, "en %.0f s" % (time.time() - t0)); break
else:
    print("no encontrado")
sh.close()
