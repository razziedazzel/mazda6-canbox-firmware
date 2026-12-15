#!/usr/bin/env python3
"""Join bootloader + app + app record into one image for the one-time SWD flash.

  tools/mkimage.py build/boot.bin build/canbox.bin build/canbox-full.bin

Layout (src/boot/bootctl.h): bootloader 0x08000000 (<= 8 KB), app 0x08002000 (<= 52 KB),
app record 0x0800F000 (magic, len, crc32, ~crc32). Ends right after the record, so an SWD
write (which erases only the pages it covers) keeps the settings page 0x0800F800.
Also checks the app the same way the bootloader does. Importable: app_check(), crc32.
"""
import struct
import sys
import zlib

BL_BASE, APP_BASE, REC_ADDR, SETTINGS = 0x08000000, 0x08002000, 0x0800F000, 0x0800F800
APP_MAX = REC_ADDR - APP_BASE
RAM_BASE, RAM_END = 0x20000000, 0x20008000
REC_MAGIC = 0x50414243


def pad4(b):
    return b + b"\xff" * (-len(b) % 4)


def app_check(app):
    """raise ValueError unless `app` looks like an app linked for 0x08002000"""
    if len(app) < 8 or len(app) > APP_MAX or len(app) % 4:
        raise ValueError(f"app size {len(app)} not in 8..{APP_MAX} or not a multiple of 4")
    sp, rst = struct.unpack_from("<II", app)
    if not (RAM_BASE + 0x400 <= sp <= RAM_END) or sp & 3:
        raise ValueError(f"initial SP 0x{sp:08x} is not in RAM")
    if not rst & 1 or not (APP_BASE + 8 <= (rst & ~1) < APP_BASE + len(app)):
        raise ValueError(f"reset vector 0x{rst:08x} is not inside an app at 0x{APP_BASE:08x} "
                         "(an old image linked for 0x08000000?)")


def main():
    boot, app_in, out = sys.argv[1:4]
    bl = open(boot, "rb").read()
    app = pad4(open(app_in, "rb").read())
    if len(bl) > APP_BASE - BL_BASE:
        sys.exit(f"bootloader is {len(bl)} bytes, > 8 KB")
    sp, rst = struct.unpack_from("<II", bl)
    if not (BL_BASE < rst < APP_BASE):
        sys.exit(f"bootloader reset vector 0x{rst:08x} is not in the bootloader area")
    app_check(app)
    crc = zlib.crc32(app) & 0xFFFFFFFF
    img = bytearray(b"\xff" * (REC_ADDR - BL_BASE))
    img[0:len(bl)] = bl
    img[APP_BASE - BL_BASE:APP_BASE - BL_BASE + len(app)] = app
    img += struct.pack("<IIII", REC_MAGIC, len(app), crc, ~crc & 0xFFFFFFFF)
    open(out, "wb").write(img)
    print(f"{out}: bootloader {len(bl)} B + app {len(app)} B (crc32 {crc:08x}) + record, {len(img)} B")


if __name__ == "__main__":
    main()
