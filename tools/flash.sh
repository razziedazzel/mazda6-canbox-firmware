#!/bin/bash
# Flash the CAN box (Nations N32G432) over SWD with the Pico debugprobe + stock OpenOCD.
# The chip-specific steps live in tools/n32g43x.tcl (no OpenOCD flash driver exists for N32G43x).
#
#   tools/flash.sh info            READ-ONLY: chip ID, option bytes, RDP state
#   tools/flash.sh backup DIR      READ-ONLY on flash: DMA copy of all 128 KB (works even under RDP1)
#   tools/flash.sh unlock          clears RDP1 = MASS ERASE. Stock is backed up in stock-backup/ and can be
#                                  written back with `write stock-backup/rz-mzd05-V0113-full-flash-128k.bin`.
#                                  Asks you to type the words unless YES=1. Never touches RDP2. Power-cycle after.
#   tools/flash.sh write FILE.bin  erase + program at 0x08000000 + verify + reset (chip must be unlocked)
#                                  v0.6+: FILE = build/canbox-full.bin (bootloader + app). App-only images
#                                  (build/canbox.bin) are refused here: they go over the UART (tools/ota.py, Car app).
#
# Wiring (docs/FLASHING.md): Pico GP2->pad4 SWCLK, GP3->pad2 SWDIO, GND->pad3, GP1->pad1 NRST.
# Pad 5 (square, 3V3) NOT connected: power the box from its own 12 V.
set -euo pipefail
cd "$(dirname "$0")/.."
OCD=(openocd -f tools/swd-pico.cfg -f tools/n32g43x.tcl)
case "${1:-}" in
  info)   "${OCD[@]}" -c init -c n32_info -c shutdown ;;
  backup) d=${2:?usage: flash.sh backup DIR}; mkdir -p "$d"
          openocd -f tools/swd-pico.cfg -c "set OUTDIR $d; set TAG a" -f tools/dma-dump.tcl
          cat "$d"/flash_a_080*.bin > "$d/full-flash-128k.bin"
          (cd "$d" && sha256sum full-flash-128k.bin)
          echo "Run it twice (TAG b) and compare: identical = a good backup" ;;
  unlock)
    echo "This ERASES the chip (clears read protection). Stock backup: stock-backup/ (SHA256SUMS)."
    if [ "${YES:-}" != 1 ]; then
      read -r -p "Type ERASE THE BOX to continue: " a
      [ "$a" = "ERASE THE BOX" ] || { echo "not confirmed, nothing done"; exit 1; }
    fi
    "${OCD[@]}" -c init -c n32_rdp_off -c shutdown ;;
  write)  f=${2:?usage: flash.sh write FILE.bin}
          # v0.6+: build/canbox.bin is the APP only (linked at 0x08002000, for over-the-air updates).
          # Over SWD write build/canbox-full.bin (bootloader + app + record) or a stock backup.
          python3 - "$f" <<'PY' || exit 1
import struct, sys
sp, rst = struct.unpack_from("<II", open(sys.argv[1], "rb").read(8))
if rst >= 0x08002000:
    sys.exit(f"{sys.argv[1]}: reset vector 0x{rst:08x} = an APP image (runs behind the bootloader). Over SWD write "
             "build/canbox-full.bin; app images go over the radio (Car app) or tools/ota.py.")
PY
          "${OCD[@]}" -c init -c "n32_write $f" -c shutdown
          # hardware reset via NRST (Pico GP1 -> pad 1): flushes the flash I-cache, starts the new code
          openocd -f tools/swd-pico-reset.cfg -c init -c "reset run" -c shutdown
          echo "flashed + NRST reset (if NRST is not wired: POWER-CYCLE the box; the chip ignores SYSRESETREQ)" ;;
  *) sed -n '2,15p' "$0"; exit 1 ;;
esac
