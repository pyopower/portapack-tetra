#!/usr/bin/env python3
"""Read a file from the PortaPack SD card with the shell's fread (hex), when frb does not answer: ppsd_hexget.py /SD/PATH local"""
import serial, sys, time, re
s = serial.Serial('/dev/ttyACM0', 115200, timeout=0.2)
def cmd(c, end=b"ch> ", t=10.0):
    s.write((c + "\r\n").encode()); data = b""; t0 = time.time()
    while not data.endswith(end) and time.time() - t0 < t: data += s.read(65536)
    return data
cmd("fclose")
size = int(re.search(rb"\n(\d+)\r", cmd("filesize " + sys.argv[1])).group(1))
if b"ok" not in cmd("fopen " + sys.argv[1]): raise SystemExit("fopen")
cmd("fseek 0")
out = bytearray()
while len(out) < size:
    n = min(2048, size - len(out))
    r = cmd("fread %d" % n)
    hexs = b"".join(re.findall(rb"^([0-9A-Fa-f]+)\r$", r, re.M))
    if not hexs: raise SystemExit("fread vacío en %d" % len(out))
    out += bytes.fromhex(hexs.decode())
cmd("fclose")
open(sys.argv[2], "wb").write(out[:size])
print(sys.argv[1], "->", sys.argv[2], len(out), "bytes")
