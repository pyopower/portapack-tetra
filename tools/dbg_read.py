#!/usr/bin/env python3
"""Read tetra_dv_dbg[] from the M4 through the USB shell (read_memory, one word per command)."""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppsd
base = int(sys.argv[1], 16); n = int(sys.argv[2]) if len(sys.argv) > 2 else 12
names = ["execute", "max ciclos execute", "execute > 0.6 ms", "max demod", "max bits", "robadas", "CRC malas",
         "trabajos perdidos", "buenas", "max decode_job", "max decimación", "max audio+informe", "SB > 0.3 ms", "lentas por bits", "huecos > 1 ms", "huecos tras llamada corta", "NB > 0.3 ms", "ultima lenta dec|dem|bits us", "rafagas en ella", "audio+informe us"]
sh = ppsd.Shell()
for i in range(n):
    lines = sh.cmd("read_memory 0x%08X" % (base + 4 * i)).decode(errors="replace").replace("\r", "").split("\n")
    v = int(lines[1].strip(), 16) if len(lines) > 1 and lines[1].strip() else None
    extra = " (%.2f ms)" % (v / 204000.0) if v is not None and i < len(names) and names[i].startswith("max") else ""
    print("%-20s %s%s" % (names[i] if i < len(names) else i, v, extra))
sh.close()
