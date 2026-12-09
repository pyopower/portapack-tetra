#!/usr/bin/env python3
"""Overnight log of the Tetra DV status struct (M4 RAM) through the USB shell, every 5 s.
Usage: tetra_status_log.py 0xADDR out.log hours   (offsets for TETRA_DV_MAGIC "TDV6", ARM layout)
If the HackRF is shared over USB/IP, set USBIP_ATTACH to the command that attaches it again
(for example "sudo usbip attach -r HOST -b BUSID"): it runs whenever /dev/ttyACM0 disappears."""
import sys, re, time, struct, os
sys.path.insert(0, os.path.dirname(__file__))
import ppsd
base = int(sys.argv[1], 16); out = open(sys.argv[2], 'a', buffering=1); end = time.time() + float(sys.argv[3]) * 3600
OFF = [0, 4, 20, 24, 28, 40, 44, 48, 52, 56, 60] + list(range(64, 96, 4)) + [96, 100, 164, 200, 204, 208, 212]
sh = None
last = None; last_t = 0
while time.time() < end:
    try:
        if sh is None:
            if not os.path.exists('/dev/ttyACM0'):
                if os.environ.get('USBIP_ATTACH'):
                    os.system(os.environ['USBIP_ATTACH'] + ' >/dev/null 2>&1')
                time.sleep(20); continue
            sh = ppsd.Shell()
        w = {}
        for o in OFF:
            r = sh.cmd("read_memory 0x%08x" % (base + o), timeout=2).decode(errors='replace')
            m = re.search(r'\n([0-9a-fA-F]+)\r?\n', r)
            w[o] = int(m.group(1), 16) if m else None
        if w[0] not in (0x54445636, 0x54445637):
            out.write(time.strftime('%H:%M:%S') + " magia distinta: %s (app reiniciada?)\n" % w[0]); time.sleep(30); continue
        b = lambda o, k: (w[o & ~3] >> (8 * ((o & 3) + k))) & 0xFF if w[o & ~3] is not None else -1
        playing, um, tn = b(20, 3), b(24, 0), b(24, 1)
        markers = [b(48, 2), b(48, 3)] + [(w[52] >> (8 * i)) & 0xFF for i in range(4)] + [w[56] & 0xFF, (w[56] >> 8) & 0xFF]
        act = [w[64 + 4 * i] for i in range(8)]
        p10 = struct.unpack('<h', struct.pack('<H', w[208] & 0xFFFF))[0]
        q = (w[208] >> 16) & 0xFF
        state = (playing, um, w[60], w[164], tuple(m for m in markers if m), tuple(a for a in act if a))
        now = time.time()
        if state != last or now - last_t > 60:
            out.write("%s seq=%d suena=%d um=%d ts=%d grupo=%d habla=%d voz_buenas=%d malas=%d activos=%s gssi=%s senal=%.1fdB calidad=%d principal=%d rafagas=%d\n" % (
                time.strftime('%H:%M:%S'), w[4], playing, um, tn, w[60], w[164], w[44], w[40],
                [m for m in markers if m], [a for a in act if a], p10 / 10, q, w[212], w[28]))
            last = state; last_t = now
    except Exception as e:
        out.write(time.strftime('%H:%M:%S') + " error: %r\n" % (e,))
        try: sh.close()
        except Exception: pass
        sh = None; time.sleep(10); continue
    time.sleep(5)
