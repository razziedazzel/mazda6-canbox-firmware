#!/usr/bin/env python3
"""Update the CAN box app over its radio UART protocol (src/boot/blcore.h) from the PC.

The radio does the same thing in the Car app (Box tab / broadcast). This tool is the bench
rehearsal and the fallback. Transports:

  --swd            through the Pico + OpenOCD: bytes are injected into the firmware's UART
                   receive ring and read back from its send ring over SWD (no serial wires needed).
                   Start OpenOCD first, in another terminal:
                     openocd -f tools/swd-pico.cfg -c init
  --serial DEV     a USB-UART on the box's white pair (19200 8N1; needs pyserial)

  tools/ota.py --swd status                 who is running (app / bootloader), versions
  tools/ota.py --swd update build/canbox.bin
  tools/ota.py --swd boot                   ask the app to reboot into the bootloader (no update)
  tools/ota.py --swd reboot                 bootloader: back to the app
"""
import argparse
import os
import socket
import struct
import subprocess
import sys
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkimage import APP_BASE, APP_MAX, app_check, pad4  # noqa: E402

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PAGE = 0x800
EV = {1: "hello", 2: "page ok", 3: "page error", 4: "done", 5: "done error", 6: "started"}
ERR = {0: "none", 1: "not started", 2: "missing data", 3: "crc", 4: "erase", 5: "program/verify",
       6: "range", 7: "not an app image"}
WHY = {1: "update requested", 2: "no valid app", 3: "app crash loop", 4: "MODE held at power-on"}


def frame(hdr, cmd, data):
    body = bytes([len(data) + 3, cmd]) + bytes(data)
    return bytes([hdr]) + body + bytes([sum(body) & 0xFF])


def cmd31(data):
    return frame(0xFD, 0x31, data)


class Parser:
    def __init__(self):
        self.buf = bytearray()

    def feed(self, data):
        out = []
        self.buf += data
        while True:
            while self.buf and self.buf[0] not in (0xFC, 0xFD):
                del self.buf[0]
            if len(self.buf) < 2:
                return out
            n = self.buf[1]
            if n < 3 or n > 39:
                del self.buf[0]
                continue
            if len(self.buf) < n + 1:
                return out
            f = bytes(self.buf[:n + 1])
            if sum(f[1:-1]) & 0xFF == f[-1]:
                out.append(f)
                del self.buf[:n + 1]
            else:
                del self.buf[0]


# ---------------- transports ----------------
class Swd:
    """OpenOCD Tcl server (port 6666). Pokes the UART rings of whatever runs (app or bootloader)."""

    RXQ, TXQ = 256, 512

    def __init__(self, host="127.0.0.1", port=6666):
        self.s = socket.create_connection((host, port), timeout=5)
        nm = os.path.expanduser("~/tools/xpack-arm-none-eabi-gcc-13.3.1-1.1/bin/arm-none-eabi-nm")
        self.syms = {}
        for kind, elf in (("app", "build/canbox.elf"), ("boot", "build/boot.elf")):
            out = subprocess.run([nm, os.path.join(HERE, elf)], capture_output=True, text=True, check=True).stdout
            d = {}
            for line in out.splitlines():
                p = line.split()
                if len(p) == 3 and p[2] in ("rxq", "txq", "rx_h", "rx_t", "tx_h"):
                    d[p[2]] = int(p[0], 16)
            self.syms[kind] = d
        self.mode = None
        self.tx_seen = 0

    def tcl(self, c):
        self.s.sendall(c.encode() + b"\x1a")
        r = b""
        while not r.endswith(b"\x1a"):
            r += self.s.recv(65536)
        return r[:-1].decode().strip()

    def rd(self, addr, width, count=1):
        v = self.tcl(f"read_memory 0x{addr:08x} {width} {count}").split()
        return [int(x, 16) for x in v]

    def wr(self, addr, width, vals):
        self.tcl(f"write_memory 0x{addr:08x} {width} {{{' '.join(hex(v) for v in vals)}}}")

    def which(self):
        vtor = self.rd(0xE000ED08, 32)[0]
        m = "boot" if vtor in (0, 0x08000000) else "app" if vtor == APP_BASE else None
        if m is None:
            raise RuntimeError(f"unexpected VTOR 0x{vtor:08x}: old firmware without the bootloader?")
        if m != self.mode:
            self.mode = m
            self.tx_seen = self.rd(self.syms[m]["tx_h"], 16)[0]
        return m

    def write(self, data):
        y = self.syms[self.which()]
        for i in range(0, len(data), 64):
            part = data[i:i + 64]
            while True:
                h, t = self.rd(y["rx_h"], 16)[0], self.rd(y["rx_t"], 16)[0]
                free = (t - h - 1) % self.RXQ
                if free >= len(part):
                    break
                time.sleep(0.005)
            first = min(len(part), self.RXQ - h)
            self.wr(y["rxq"] + h, 8, list(part[:first]))
            if first < len(part):
                self.wr(y["rxq"], 8, list(part[first:]))
            self.wr(y["rx_h"], 16, [(h + len(part)) % self.RXQ])
        time.sleep(len(data) * 10 / 19200)  # keep the real line rate, like the radio

    def read(self):
        try:
            y = self.syms[self.which()]
        except RuntimeError:
            return b""
        h = self.rd(y["tx_h"], 16)[0]
        if h == self.tx_seen:
            return b""
        n = (h - self.tx_seen) % self.TXQ
        idx = [(self.tx_seen + i) % self.TXQ for i in range(n)]
        buf = self.rd(y["txq"], 8, self.TXQ)
        self.tx_seen = h
        return bytes(buf[i] for i in idx)


class Pipe:
    """a local program on stdin/stdout (build/bl_sim = the real protocol code with a fake flash)"""

    def __init__(self, cmd):
        import fcntl
        self.p = subprocess.Popen(cmd, shell=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        fl = fcntl.fcntl(self.p.stdout, fcntl.F_GETFL)
        fcntl.fcntl(self.p.stdout, fcntl.F_SETFL, fl | os.O_NONBLOCK)

    def write(self, data):
        self.p.stdin.write(data)
        self.p.stdin.flush()
        time.sleep(len(data) * 10 / 19200)

    def read(self):
        try:
            return self.p.stdout.read() or b""
        except BlockingIOError:
            return b""

    def close(self):
        self.p.stdin.close()
        self.p.wait(5)


class Serial:
    def __init__(self, dev):
        import serial  # pyserial
        self.p = serial.Serial(dev, 19200, timeout=0.02)

    def write(self, data):
        self.p.write(data)
        self.p.flush()

    def read(self):
        return self.p.read(4096)


# ---------------- protocol ----------------
class Box:
    def __init__(self, t, verbose=False):
        self.t, self.p, self.v = t, Parser(), verbose

    def send(self, data):
        self.t.write(cmd31(data))

    def wait(self, pred, timeout):
        end = time.time() + timeout
        while time.time() < end:
            for f in self.p.feed(self.t.read()):
                if self.v:
                    print("  <", f.hex(" "))
                r = pred(f)
                if r is not None:
                    return r
            time.sleep(0.02)
        return None

    @staticmethod
    def ev(f):
        """(EV, P1..P4) of a bootloader event frame FC 09 31 06 ..., else None"""
        if len(f) == 10 and f[0] == 0xFC and f[2] == 0x31 and f[3] == 0x06:
            return f[4], f[5], f[6], f[7], f[8]
        return None

    @staticmethod
    def status(f):
        if len(f) == 10 and f[0] == 0xFC and f[2] == 0x31 and f[3] == 0x04:
            return f[4], f[5], f[6]
        return None

    def enter_bootloader(self, tries=4):
        for _ in range(tries):
            self.send(b"\x0fBOOT")
            h = self.wait(lambda f: self.ev(f) if self.ev(f) and self.ev(f)[0] == 1 else None, 4)
            if h:
                return h
        return None


def do_update(box, path, chunk):
    app = pad4(open(path, "rb").read())
    app_check(app)
    crc = zlib.crc32(app) & 0xFFFFFFFF
    pages = (len(app) + PAGE - 1) // PAGE
    print(f"{path}: {len(app)} bytes, {pages} pages, crc32 {crc:08x}")
    h = box.enter_bootloader()
    if not h:
        sys.exit("no bootloader hello (is v0.6+ with the bootloader on the box?)")
    print(f"bootloader v{h[1]} ({WHY.get(h[2], h[2])}), valid app: {bool(h[3])}")
    box.send(b"\x13")
    r = box.wait(lambda f: box.ev(f) if box.ev(f) and box.ev(f)[0] in (5, 6) else None, 5)
    if not r or r[0] != 6:
        sys.exit(f"START failed: {r}")
    t0 = time.time()
    for pg in range(pages):
        data = app[pg * PAGE:(pg + 1) * PAGE].ljust(PAGE, b"\xff")
        pcrc = zlib.crc32(data) & 0xFFFFFFFF
        for attempt in range(6):
            for off in range(0, PAGE, chunk):
                box.send(bytes([0x10, pg, off >> 8, off & 0xFF]) + data[off:off + chunk])
            box.send(bytes([0x11, pg]) + struct.pack(">I", pcrc))
            r = box.wait(lambda f: box.ev(f) if box.ev(f) and box.ev(f)[0] in (2, 3) and box.ev(f)[1] == pg else None, 3)
            if r and r[0] == 2:
                break
            print(f"  page {pg}: {('error ' + ERR.get(r[2], str(r[2]))) if r else 'no answer'}, again")
        else:
            sys.exit(f"page {pg} failed 6 times; the bootloader stays and waits, run the update again")
        print(f"  page {pg + 1}/{pages} ok")
    box.send(bytes([0x12]) + struct.pack(">II", len(app), crc))
    r = box.wait(lambda f: box.ev(f) if box.ev(f) and box.ev(f)[0] in (4, 5) else None, 5)
    if not r or r[0] != 4:
        sys.exit(f"FINISH failed: {ERR.get(r[2], r) if r else 'no answer'}")
    print(f"written + verified in {time.time() - t0:.1f} s; box reboots into the new app")
    s = box.wait(box.status, 15)
    print(f"app running: fw {s[0]}.{s[1]} flags 0x{s[2]:02x}" if s else "no app status frame within 15 s (check it)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--swd", action="store_true")
    g.add_argument("--serial")
    g.add_argument("--pipe", help=argparse.SUPPRESS)
    ap.add_argument("-v", action="store_true", help="print every frame from the box")
    ap.add_argument("--chunk", type=int, default=32, choices=(4, 8, 16, 32))
    ap.add_argument("cmd", choices=("status", "update", "boot", "reboot"))
    ap.add_argument("file", nargs="?")
    a = ap.parse_args()
    box = Box(Swd() if a.swd else Pipe(a.pipe) if a.pipe else Serial(a.serial), a.v)
    if a.cmd == "status":
        if a.swd:
            print("running:", box.t.which())
        r = box.wait(lambda f: box.status(f) or box.ev(f), 11)
        print(r)
    elif a.cmd == "boot":
        print(box.enter_bootloader())
    elif a.cmd == "reboot":
        box.send(b"\x14")
    else:
        if not a.file:
            sys.exit("update needs the app .bin (build/canbox.bin)")
        do_update(box, a.file, a.chunk)
    if hasattr(box.t, "close"):
        box.t.close()


if __name__ == "__main__":
    main()
