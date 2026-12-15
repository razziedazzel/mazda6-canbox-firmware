#!/bin/bash
# Bench rehearsal of the over-the-air update, with the Pico still on SWD (the safety net).
# Run AFTER `tools/flash.sh write build/canbox-full.bin`. Box on 12 V, Pico on SWD.
# Bytes go into the firmware's UART receive ring over SWD, so no serial wiring is needed, and the
# code path on the chip is the same as from the radio (same parser, same flash writes, same resets).
#
#   1. app running?  status frame fw 0.6 + flag 0x20 (bootloader present)
#   2. full update app -> bootloader -> 5 pages -> record -> reset -> new app (the radio's job)
#   3. recovery: bootloader START (app invalid) + reboot = "power lost mid-update" -> the
#      bootloader must stay (no valid app) -> update again -> app runs
set -euo pipefail
cd "$(dirname "$0")/.."
make -s
openocd -f tools/swd-pico.cfg -c "adapter speed ${SWD_KHZ:-250}" -c init >/tmp/canbox-ocd.log 2>&1 &
OCD=$!
trap 'kill $OCD 2>/dev/null' EXIT
sleep 2
step() { echo; echo "=== $*"; }
step "1. who runs"
python3 tools/ota.py --swd status
step "2. update over the UART protocol"
python3 tools/ota.py --swd update build/canbox.bin
step "3a. interrupted update: enter bootloader, START (invalidates the app), reboot"
python3 - <<'PY'
import sys, time
sys.path.insert(0, "tools")
import ota
b = ota.Box(ota.Swd())
h = b.enter_bootloader()
assert h, "no hello"
b.send(b"\x13")
r = b.wait(lambda f: b.ev(f) if b.ev(f) and b.ev(f)[0] == 6 else None, 5)
assert r, "no START ack"
b.send(b"\x14")
time.sleep(2.5)
h = b.wait(lambda f: b.ev(f) if b.ev(f) and b.ev(f)[0] == 1 else None, 4)
print("after reboot:", b.t.which(), "hello", h)
assert b.t.which() == "boot" and h and h[2] == 2 and h[3] == 0, "bootloader should stay with 'no valid app'"
print("OK: bootloader stays and waits")
PY
step "3b. recover"
python3 tools/ota.py --swd update build/canbox.bin
echo; echo "ALL OK: the box can be updated from the radio. The Pico can come off."
