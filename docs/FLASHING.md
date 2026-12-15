# Backing up, unlocking and flashing the box

Everything here uses **stock OpenOCD** (0.12+) and a **Raspberry Pi Pico** flashed with
[debugprobe](https://github.com/raspberrypi/debugprobe) (`debugprobe_on_pico.uf2`). No vendor tools.
There is no OpenOCD flash driver for the N32G43x family, so `tools/n32g43x.tcl` drives the flash
controller directly with register writes taken from the Nations SDK (`n32g43x_flash.c`).

`tools/flash.sh` wraps it all:

```
tools/flash.sh info              # read-only: chip ID, option bytes, read-protection state
tools/flash.sh backup DIR        # read-only on flash: DMA copy of all 128 KB (works under the read lock)
tools/flash.sh unlock            # clears read protection = MASS ERASE (asks you to type a phrase)
tools/flash.sh write FILE.bin    # erase + program at 0x08000000 + verify + NRST reset
```

Wire the Pico as in [HARDWARE.md](HARDWARE.md), power the box from 12 V, plug the Pico into USB.

## 1. Look (read-only)
`tools/flash.sh info` should print `DBG_ID 0x31244317 dev 0x432` and `RDP1 ON` on a stock box.
With RDP level 1 the debugger can read SRAM, peripherals and the option bytes, but **not flash**,
and it can't halt the core.

## 2. Back up the stock firmware first (even though it's "read-protected")
RDP L1 blocks the *debugger* from flash, but **not the chip's own DMA engine**. `tools/dma-dump.tcl`
turns on the DMA clock, has DMA channel 1 copy flash to SRAM in 16 KB chunks (memory-to-memory,
`CHCFG = 0x6AC1`), and reads the SRAM out over SWD. It writes only the DMA registers, the DMA clock
bit and an SRAM buffer; flash and option bytes are never touched.

```
tools/flash.sh backup ~/canbox-backup      # -> full-flash-128k.bin + its SHA-256
```
Run it twice and check both files are identical. Compare with `stock-backup/SHA256SUMS`: if your box
also runs V0113 they should match, and `stock-backup/` already holds a copy.

## 3. Unlock (one-way: erases the chip)
`tools/flash.sh unlock` performs the SDK's `FLASH_ReadOutProtectionL1(DISABLE)`:
1. unlock the flash controller (`KEYR`) and the option bytes (`OPTKEY`), keys `0x45670123`, `0xCDEF89AB`;
2. option-byte erase (`CTRL.OPTER` + `START`), wait for `BUSY` to clear;
3. option-byte program (`CTRL.OPTPG`), write the 32-bit word `0x000700A5` (RDP1 = `0xA5` = off,
   user bits kept) to `0x1FFFF800`.

Then **power-cycle the box**. On power-up the chip sees RDP off and mass-erases the main flash.
`tools/flash.sh info` now shows `RDP1 off`, and flash reads as `0xFF`.
**Never touch `0x1FFFF810` (RDP level 2):** writing `0x33` there kills the debug port permanently.

## 4. Flash (once, over SWD)
```
make                                        # -> build/canbox-full.bin = bootloader + app + app record
tools/flash.sh write build/canbox-full.bin
```
Our firmware never sets read protection, so you can always reflash over SWD.
Since v0.6 the image carries **our own bootloader** (8 KB at `0x08000000`), and every later update goes
over the radio's serial link ([section 6](#6-updates-over-the-air-v06)). `flash.sh` refuses the app-only
`build/canbox.bin` (linked at `0x08002000`) so it can't be written to the wrong place.

Before taking the Pico off, rehearse an over-the-air update on the bench:
```
tools/bench-ota.sh
```
It injects the bytes into the firmware's UART receive ring over SWD (no serial wiring), so the chip
runs exactly the code path the radio will use: app → bootloader → pages → record → reset → new app,
then an interrupted update (bootloader must stay), then the recovery.

## 5. Restore stock (any time)
```
tools/flash.sh write stock-backup/rz-mzd05-V0113-full-flash-128k.bin
```
Writes bootloader + application. Then power-cycle. (Stock will run unlocked, which is fine.)

## 6. Updates over the air (v0.6+)
Flash layout: bootloader `0x08000000` (8 KB, only ever written over SWD), app `0x08002000` (≤ 52 KB),
app record `0x0800F000` (length + CRC-32, written last), settings `0x0800F800`.

At power-on the bootloader starts the app in ~35 ms unless one of these holds, in which case it stays
and waits for an update on the UART:
- the app asked for it (radio sent `FD 08 31 0F 'BOOT'`);
- there is no valid app (no record, or the CRC-32 doesn't match: e.g. power lost mid-update);
- the app started 3 times without running 10 s (crash / watchdog loop);
- **MODE is held on the steering wheel for 1.5 s while the box powers up** (escape hatch if an app
  runs but misbehaves).

The update protocol is in [PROTOCOL.md](PROTOCOL.md#firmware-update-v06). Updaters:
- on the radio: the **Car app** (Box tab, or `am broadcast -a com.mazda.car.BOX_UPDATE`), file
  `/sdcard/canbox/canbox.bin`;
- from a PC: `tools/ota.py --swd update build/canbox.bin` (Pico) or `--serial /dev/ttyUSB0` (USB-UART
  on the radio wires).

An app update takes ~10 s. If it stops half-way, nothing is lost: the bootloader keeps waiting and the
same update can be run again. The bootloader refuses to erase anything outside the app area and the
record, so it can never overwrite itself or the settings.

## Lessons that cost time
- **Flash erase/program needs the HSI oscillator running.** After reset the chip runs on MSI with
  HSI off, and a page erase then sits at `BUSY` forever. `n32g43x.tcl` switches HSI on first.
- **32-bit writes only** to flash (`FLASH_ProgramWord`).
- **Reset with NRST after flashing.** OpenOCD's default `reset` only resets the core; the flash
  instruction cache keeps the old code and the new firmware HardFaults in stale code. A hardware NRST
  pulse (the `swd-pico-reset.cfg` config, needs the NRST wire) or a power-cycle clears it. The chip
  also ignored `SYSRESETREQ` from the debugger in our tests.
- Jim Tcl's `string length` counts UTF-8 characters, not bytes: loop over the file size instead.
- Page size is 2 KB. Our firmware keeps its settings in the page at `0x0800F800`; `flash.sh write`
  only erases the pages the image covers, so settings survive firmware updates.
