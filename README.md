# Custom firmware for the Raise RZ-MZD05 Mazda 6 CAN box

**Got one of these boxes behind an aftermarket Android radio in a Mazda 6, and wondered whether you
could make it do more? Yes, you can.** This repo has everything to back it up, unlock it, flash your
own firmware and put stock back if you change your mind.

The box sits between a 2008-2012 Mazda 6 (GH) and a Flyaudio/AICT-based Android head unit. Its stock
firmware is read-protected and **drops the steering-wheel MODE button**. This replacement firmware
does everything stock did, byte for byte where the car can tell, plus:

- **MODE works** (the voltage was always there; stock just ignored it)
- **volume keys repeat when held**, faster the longer you hold
- **Mute tap / Mute hold** are different (hold = whatever the radio wants, e.g. screen off)
- **engine RPM, coolant, reverse and tire pressures + temperatures** reported to the radio (the box polls
  the instrument cluster's TPMS over the low-speed CAN bus)
- **temporary text on the little center display** (e.g. `VOL 18`) that gives the display back by itself
- **`VOL ▲` / `VOL ▼` drawn by the box itself** the instant you press the wheel key (no radio round trip)
- **MODE tap / MODE hold** are different too (hold = cancel / go home, whatever the radio wants)
- the display's **audio icons** (♫, ☎, ST, RPT, RDM, CAT, DISC IN, …) can be switched from the radio; the
  bit map is in [PROTOCOL.md](docs/PROTOCOL.md)
- no more half-old/half-new text when the display changes (both CAN halves come from one snapshot)
- a **welcome message** at power-on (on/off/your own text, set from the radio)
- all 12 characters of the center display (stock radios only ever got 11 on screen)

Tested in a 2010 Mazda 6, US market, 2.5 L, with an RK3326 Android 8.1 head unit.

## What you need
- a Raspberry Pi Pico (any) flashed with [debugprobe](https://github.com/raspberrypi/debugprobe), 4 thin wires
- OpenOCD (stock, 0.12+), the `arm-none-eabi-gcc` toolchain, `make`
- a 12 V bench supply for the box (or do it in the car)

## Quick start
```
make test                               # PC unit tests of the firmware logic
make                                    # -> build/canbox-full.bin (bootloader + app)
tools/flash.sh info                     # read-only: is it the same chip?
tools/flash.sh backup ~/canbox-backup   # back up YOUR box first (works despite the read lock)
tools/flash.sh unlock                   # one-way: removes read protection, erases the chip; power-cycle
tools/flash.sh write build/canbox-full.bin   # flash (once)
tools/bench-ota.sh                      # rehearse an over-the-air update before the Pico comes off
```
After that, updates go over the radio's serial link (`build/canbox.bin`, see docs/FLASHING.md §6).
Undo at any time: `tools/flash.sh write stock-backup/rz-mzd05-V0113-full-flash-128k.bin`.

## The interesting findings
- The chip is a **Nations N32G432**, not the N32G45x it looks like ([HARDWARE.md](docs/HARDWARE.md)).
- **Read protection (RDP L1) doesn't stop the chip's own DMA from reading flash.** That's how the stock
  firmware was backed up before the wipe ([FLASHING.md](docs/FLASHING.md)).
- No OpenOCD flash driver exists for the N32G43x; a ~100-line Tcl script driving the flash registers
  does the job (needs the HSI oscillator on, and an NRST reset afterwards).
- The pin map was read from the **running stock firmware's peripheral registers** over SWD, and the
  steering ladder input was then found in the stock code itself.
- The radio side needs no root: the Flyaudio car service exports send/receive to anyone
  ([RADIO-SIDE.md](docs/RADIO-SIDE.md)).

## Docs
- [docs/HARDWARE.md](docs/HARDWARE.md): chip, SWD pads, pin map, wiring, steering-wheel ladder
- [docs/FLASHING.md](docs/FLASHING.md): backup under the read lock, unlock, flash, restore, pitfalls
- [docs/PROTOCOL.md](docs/PROTOCOL.md): radio ↔ box serial protocol, the car's CAN frames, our extensions
- [docs/RADIO-SIDE.md](docs/RADIO-SIDE.md): talking to the box from an Android app; `radio-example/`

## Layout
```
src/core/        hardware-free firmware logic (also built for the PC tests)
src/board/       N32G432 drivers: clocks, UART, CAN, ADC, watchdog, settings page, linker script
test/            PC tests (expected bytes come from captures of the stock box)
tools/           flash.sh, n32g43x.tcl (flash/unlock), dma-dump.tcl (backup), Pico SWD configs
vendor/nations/  Nations N32G432 SDK subset (their license)
stock-backup/    the stock V0113 firmware (bootloader + app) and a register dump of it running
radio-example/   Android code for the radio side
```

## Other cars / boxes
The logic is in `src/core/` and only `mazda.c` and the ladder windows in `swc.c` are car-specific. Other
Raise boxes on Nations chips should follow the same backup → unlock → flash path; check your chip ID first.

## License
MIT for our code (`LICENSE`). `vendor/nations/` is Nations Technologies' SDK under its own license.
`stock-backup/` is Raise's original firmware, included only so owners can restore their own box.
No warranty: you can brick your box. Back up first.
