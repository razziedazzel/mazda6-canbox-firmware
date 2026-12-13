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
| `0x28F` | idle `80 00 00 00 00 00 00 00` | clock buttons: CLOCK → b4 `10` + b7 `04`; HOUR → b7 `10`; MINUTE → b7 `08` (held while pressed; the car acks each step with `0x401` b0 = `04`) |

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
| `04` status (10 s) | fw major | fw minor | flags: 01 CAN rx, 02 engine live, 04 TPMS on, 08 ladder fault, 10 welcome on | ladder ADC hi | lo |
| `05` key gesture | `01` = Mute held ≥ 0.8 s (no mute is sent) | 0 | 0 | 0 | 0 |

Tire slots are wheel units, not positions (they move when tires are rotated); the radio maps them.

### Radio → box: `FD LEN 31 SUB …`
| Frame | Meaning |
|---|---|
| `FD 11 31 01 DUR <12 chars> SUM` | overlay text for DUR × 100 ms over whatever the radio shows; the radio's own text comes back by itself. DUR 0 = remove now. |
| `FD 07 31 02 DLY PER FAST SUM` | volume-key auto-repeat timing in 10 ms units (DLY 0 = off). Default 400 / 150 / 100 ms. |
| `FD 05 31 03 ON SUM` | welcome text at power-on on/off, stored in the box's flash |
| `FD 11 31 03 01 <12 chars> SUM` | the same, with a new welcome text |

### Key behaviour in our firmware
- Volume keys auto-repeat while held (faster after 1.5 s). The stock box didn't; the radio doesn't repeat by itself.
- Mute is sent on **release** (tap), so a hold can mean something else (`FC 09 31 05 01`).
- MODE is sent like the other keys (`FC 04 12 11`).
