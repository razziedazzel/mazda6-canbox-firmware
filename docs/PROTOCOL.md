# Protocols: radio ↔ box (UART) and box ↔ car (CAN)

## Radio ↔ box serial link (Raise protocol)
19200 baud 8N1, the radio's `/dev/ttyS2`, owned by `com.flyaudio.carservice`.

Frame: `HDR LEN CMD DATA… SUM`
- `HDR` = `FC` box → radio, `FD` radio → box (the stock box also sends some `FD` frames, see below)
- `LEN` = number of bytes after `HDR`, counting `LEN` itself and `SUM` (frame size = `LEN + 1`)
- `SUM` = `(LEN + CMD + sum(DATA)) & 0xFF`

The radio's stock Car app logs every frame both ways to `/sdcard/carLog/<profile>_MM-DD.txt`
(`toCan` = radio → box, `fromCan` = box → radio). That log is the best reverse-engineering tool there is.

### Box → radio (stock)
| Frame | Meaning |
|---|---|
| `FC 04 12 <code> SUM` | steering key pressed: `14` Vol+, `15` Vol−, `13` Seek up, `12` Seek down, `16` Mute, `11` MODE (the radio maps it to `flyaudio.intent.action.MEDIA_SOURCE`; stock never sends it) |
| `FC 04 12 00 16` | key released |
| `FC 0B 40 00×8 4B` | heartbeat, every 6 s; no handshake at boot |
| `FD …` | stock "info" frames. **Careful:** the stock Car app opens its A/C screen for most `FD` frames from the box. Our firmware sends only `FC`. |

### Radio → box (stock)
| Frame | Meaning |
|---|---|
| `FD 0F 07 <12 chars> SUM` | text for the little center display (ASCII, `0xDF` = °, `0x1C`-`0x1F` arrows) |
| `FD 05 06 KK 00 SUM` | car-clock buttons held: `20` CLOCK, `40` HOUR, `80` MINUTE; `00` = released |
| `FD 05 85 HH MM SUM` | the radio's time, once a minute (the car ignores it; the display keeps its own clock) |

## Box ↔ car (MS-CAN "can1", 125 kbit/s)
The box must send these four frames from power-on, every 100 ms, ~20 ms apart, in this order.
**Without them the center display freezes.**

| ID | Data | Meaning |
|---|---|---|
| `0x290` | `C0` + text chars 1-7 | display text, left part |
| `0x291` | `87` + text chars 8-12 + `20 20` | display text, right part |
| `0x292` | `00 00 00 00 20 00 00 00` | constant |
| `0x28F` | idle `80 00 00 00 00 00 00 00` | clock buttons: HOUR → b7 `10`; MINUTE → b7 `08` (held while pressed; each press steps +1 directly, minutes wrap without touching the hour; the car acks each step with `0x401` b0 = `04`). CLOCK → b4 `10` + b7 `04` did nothing useful on our display. Also the **audio icons**, see below. |

**Audio icons in `0x28F`** (found by flipping one bit at a time and watching the display):

| Byte | Bit | Icon |
|---|---|---|
| b0 | `01` / `02` / `04` / `10` / `40` | AF / RDM / RPT / ST / DISC IN (`80` = the idle bit, always set) |
| b1 | `10` / `20` / `40` / `80` | AUTO-M / TP / TA / PTY |
| b3 | `20` | small `:` mark between text cells |
| b4 | `01` | telephone · **`02` = display self-test (every segment on, text blank): don't set it** |
| b7 | `20` / `40` | CAT / music note |

No icon bits were found in `0x290`/`0x291`/`0x292` byte 0 or the `0x291` padding bytes. The trip-computer and
climate segments of the display (fuel economy, outside temperature, A/C) are driven by other modules.

The display shows **12 characters**. (Radios sending text through the stock box only ever got 11 on
screen; our firmware passes all 12.)

Frames the box reads:
| ID | Use |
|---|---|
| `0x423` | b0 speed, b2-b3 RPM × 4, b4 coolant °C + 40 |
| `0x39E` | b2 bit 7 = reverse |
| `0x720` → `0x728` | UDS ReadDataByIdentifier to the cluster (the TPMS receiver): DIDs `2A05`-`2A08` pressure (psi × 5), `2A0A`-`2A0D` air temperature (°C + 50), wheel units 1-4; 0 = sensor asleep. Polled only while the engine runs, backs off if another tester talks. |

## Our extensions (firmware 0.4+)
Both directions use command `0x31`. The radio's car service passes `FC 09 31 …` frames untouched to
every registered listener (`registerCarDataListener`), and the stock Car app ignores them.

### Box → radio: `FC 09 31 TYPE P0 P1 P2 P3 P4 SUM`
| TYPE | P0 | P1 | P2 | P3 | P4 |
|---|---|---|---|---|---|
| `01` engine (1 s) | RPM×4 hi | RPM×4 lo | coolant °C + 40 | speed raw | b0 reverse, b1 reverse known |
| `02` tire pressure | WU1 psi×5 | WU2 | WU3 | WU4 | fresh mask |
| `03` tire temperature | WU1 °C+50 | WU2 | WU3 | WU4 | fresh mask |
| `04` status (10 s) | fw major | fw minor | flags: 01 CAN rx, 02 engine live, 04 TPMS on, 08 ladder fault, 10 welcome on, 20 bootloader present, 40 box draws VOL arrows | ladder ADC hi | lo |
| `05` key gesture | `01` = Mute held ≥ 0.8 s (no mute is sent); `02` = MODE held ≥ 0.8 s (0.10+, no MODE key is sent) | 0 | 0 | 0 | 0 |

Tire slots are wheel units, not positions (they move when tires are rotated); the radio maps them.

### Radio → box: `FD LEN 31 SUB …`
| Frame | Meaning |
|---|---|
| `FD 11 31 01 DUR <12 chars> SUM` | overlay text for DUR × 100 ms over whatever the radio shows; the radio's own text comes back by itself. DUR 0 = remove now. |
| `FD 07 31 02 DLY PER FAST SUM` | volume-key auto-repeat timing in 10 ms units (DLY 0 = off). Default 400 / 150 / 100 ms. |
| `FD 05 31 03 ON SUM` | welcome text at power-on on/off, stored in the box's flash |
| `FD 11 31 03 01 <12 chars> SUM` | the same, with a new welcome text |
| `FD 05 31 04 ON SUM` | (0.9+) ON 1 = the box itself shows `VOL ▲` / `VOL ▼` for 2 s the moment Vol+/Vol- is pressed (and on each repeat), stored; the radio still gets the key |
| `FD 08 31 05 F B VAL MASK SUM` | (0.11+) bit override in the box's CAN output: frame F (0 = `0x290`, 1 = `0x291`, 2 = `0x292`, 3 = `0x28F`), byte B, `out = (out & ~MASK) \| (VAL & MASK)`; RAM only. Used for the icons. `FD 04 31 05 SUM` clears all. |

### Key behaviour in our firmware
- Volume keys auto-repeat while held (faster after 1.5 s). The stock box didn't; the radio doesn't repeat by itself.
- Mute is sent on **release** (tap), so a hold can mean something else (`FC 09 31 05 01`).
- MODE (`FC 04 12 11`) is sent on **release** too (0.10+), so a hold can mean something else (`FC 09 31 05 02`).
- The text is snapshotted once per CAN burst, so `0x290` and `0x291` always carry the same text (0.8+; before, a
  new text arriving between the two frames showed half old, half new), and a changed text goes out at once.

## Firmware update (v0.6+)
Same framing and the same `0x31` command byte. Radio → box:

| Frame | Meaning |
|---|---|
| `FD 08 31 0F 42 4F 4F 54 SUM` (`'BOOT'`) | app: reboot into the bootloader and stay; bootloader: answer with a hello |
| `FD 04 31 13 SUM` | START: erase the app record (the old app is invalid from here on) |
| `FD LEN 31 10 PG OFH OFL d0…dN SUM` | 4…32 data bytes (multiple of 4) at byte offset `OF` of app page `PG` (2 KB pages, page 0 = `0x08002000`) |
| `FD 09 31 11 PG C3 C2 C1 C0 SUM` | COMMIT page `PG`: all 2048 bytes received and CRC-32 `C` matches → erase, program, read back |
| `FD 0D 31 12 L3…L0 C3…C0 SUM` | FINISH: the image is `L` bytes with CRC-32 `C` → check flash, write the app record, reboot into the app ~0.3 s later |
| `FD 04 31 14 SUM` | REBOOT now |

Box (bootloader) → radio, in the `FC 09 31 TYPE …` shape the radio's car service passes through, `TYPE 06`:

| `EV` | `P1` | `P2` | `P3` | `P4` |
|---|---|---|---|---|
| `01` hello (every 1 s) | bootloader version | why it stayed: 1 asked, 2 no valid app, 3 crash loop, 4 MODE held | 1 = valid app | last error |
| `02` page ok | page | | | |
| `03` page error | page | error | | |
| `04` finish ok | length ÷ 65536 | length ÷ 256 | | |
| `05` finish error | | error | | |
| `06` started | max pages (26) | page size ÷ 256 (8) | bootloader version | |

Errors: 1 not started, 2 missing data, 3 CRC, 4 erase, 5 program/verify, 6 out of range, 7 not an app
image. CRC-32 is the zlib one. The bootloader also sends the stock heartbeat every 6 s. The app's status
frame (`TYPE 04`) has flag `0x20` when it runs behind the bootloader.
