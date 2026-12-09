#!/usr/bin/env python3
"""Upload a folder tree to the PortaPack SD card through the USB shell (resumable: files already there with the
same size are skipped). Usage: ppsd_putdir.py local_dir /SD/DIR"""
import os, sys, re, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppsd
src, dst = sys.argv[1].rstrip("/"), sys.argv[2].rstrip("/")
sh = ppsd.Shell()
files = sorted(os.path.join(r, f) for r, _, fs in os.walk(src) for f in fs if not f.endswith(".verify"))
made = set()
t0 = time.time(); done = 0
for i, f in enumerate(files):
    rel = os.path.relpath(f, src).replace(os.sep, "/")
    remote = dst + "/" + rel
    parts = remote.split("/")[1:-1]
    for k in range(1, len(parts) + 1):
        d = "/" + "/".join(parts[:k])
        if d not in made: sh.cmd("mkdir " + d); made.add(d)
    m = re.search(rb"\n(\d+)\r", sh.cmd("filesize " + remote))
    if m and int(m.group(1)) == os.path.getsize(f): continue
    ppsd.put(sh, f, remote)
    done += 1
    if done % 20 == 0: print("%d/%d  %.0f s" % (i + 1, len(files), time.time() - t0), flush=True)
sh.cmd("fclose")
print("listo:", done, "subidos de", len(files), "en %.0f s" % (time.time() - t0))
