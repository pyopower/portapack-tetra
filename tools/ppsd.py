#!/usr/bin/env python3
"""Files on the PortaPack SD card through the Mayhem USB serial shell (no need to take the card out).
  ppsd.py get /SD/PATH local_file      read (frb, binary)
  ppsd.py put local_file /SD/PATH      write (fwb, binary)
  ppsd.py cmd "shell command" ...      run commands and print the answers
"""
import os, sys, termios, time, select

DEV = os.environ.get("PP_DEV", "/dev/ttyACM0")


class Shell:
    def __init__(self):
        self.fd = os.open(DEV, os.O_RDWR | os.O_NOCTTY)
        a = termios.tcgetattr(self.fd)
        a[0] = 0; a[1] = 0; a[3] = 0; a[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD
        a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 1
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        time.sleep(0.2); termios.tcflush(self.fd, termios.TCIFLUSH)
        self.cmd("", 1.0)

    def read_until(self, end, timeout):
        out = b""; t = time.time()
        while time.time() - t < timeout:
            r, _, _ = select.select([self.fd], [], [], 0.2)
            if r:
                out += os.read(self.fd, 65536); t = time.time()
                if out.endswith(end): break
        return out

    def cmd(self, c, timeout=8.0):
        os.write(self.fd, (c + "\r\n").encode())
        return self.read_until(b"ch> ", timeout)

    def close(self):
        os.close(self.fd)


def get(sh, remote, local):
    size = int([l for l in sh.cmd("filesize " + remote).decode().split() if l.isdigit()][0])
    sh.cmd("fopen " + remote); sh.cmd("fseek 0")
    data = bytearray(); t0 = time.time()
    while len(data) < size:
        n = min(8192, size - len(data))
        os.write(sh.fd, ("frb %d\r\n" % n).encode())
        raw = sh.read_until(b"ok\r\nch> ", 20.0)
        hdr = ("frb %d\r\n" % n).encode()
        body = raw[len(hdr):] if raw.startswith(hdr) else raw[raw.find(b"\n") + 1:]
        tail = b"\r\nok\r\nch> "
        if not body.endswith(tail): raise SystemExit("respuesta inesperada en %d" % len(data))
        chunk = body[:-len(tail)]
        if len(chunk) != n: raise SystemExit("leídos %d de %d en %d" % (len(chunk), n, len(data)))
        data += chunk
    sh.cmd("fclose")
    open(local, "wb").write(data)
    el = time.time() - t0
    print("%s -> %s: %d bytes en %.1f s (%.0f KB/s)" % (remote, local, size, el, size / 1024 / max(el, 1e-3)))


def put(sh, local, remote):
    import zlib
    data = open(local, "rb").read()
    sh.cmd("unlink " + remote)
    r = sh.cmd("fopen " + remote).decode(errors="replace")
    if "ok" not in r: raise SystemExit("fopen: " + r)
    t0 = time.time(); off = 0
    while off < len(data):
        chunk = data[off:off + 64]   # <= the shell input queue (128 B): bigger writes deadlock the PortaPack
        os.write(sh.fd, ("fwb %d\r" % len(chunk)).encode())   # only CR: a LF would be taken as the first data byte
        hdr = sh.read_until(b"bytes\r\n", 5.0)
        if b"send" not in hdr: raise SystemExit("fwb: " + hdr.decode(errors="replace"))
        os.write(sh.fd, chunk)
        ack = sh.read_until(b"ch> ", 10.0)
        if b"ok" not in ack: raise SystemExit("escritura en %d: %s" % (off, ack.decode(errors="replace")))
        off += len(chunk)
    sh.cmd("fclose")
    el = time.time() - t0
    # verify by reading it back (Mayhem's crc32 command uses another CRC variant)
    tmp = local + ".verify"
    get(sh, remote, tmp)
    ok = open(tmp, "rb").read() == data
    os.unlink(tmp)
    print("%s -> %s: %d bytes en %.1f s, lectura de vuelta %s" % (local, remote, len(data), el, "idéntica" if ok else "DISTINTA"))
    if not ok: raise SystemExit(1)


if __name__ == "__main__":
    sh = Shell()
    try:
        if sys.argv[1] == "get":
            get(sh, sys.argv[2], sys.argv[3])
        elif sys.argv[1] == "put":
            put(sh, sys.argv[2], sys.argv[3])
        elif sys.argv[1] == "cmd":
            for c in sys.argv[2:]:
                if c.startswith("sleep "): time.sleep(float(c[6:])); continue
                print(sh.cmd(c).decode(errors="replace").replace("\r", "").rstrip())
        else:
            raise SystemExit(__doc__)
    finally:
        sh.close()
