# Hardware: the Raise RZ-MZD05 CAN box

The box that sits between a Mazda 6 (GH, 2008-2012) and an aftermarket Android head unit
(Flyaudio/AICT firmware, the "Car" app with the Raise / Mazda 6 profile). Label: **RZ-MZD05**,
stock firmware **MZD-RZ-05-0113-N12** (V0113), bootloader **IAP-RZ-00-0002-N12**.

## The chip
- **Nations N32G432** (Cortex-M4F, LQFP-48), 128 KB flash, 32 KB SRAM, 24 MHz crystal.
- `DBG_ID` (0xE0042000) = `0x31244317` → device 0x432. SWD `DPIDR` = `0x2ba01477`.
- Easy to mistake for an N32G45x (same core, same SWD ID). The giveaway is the GPIO block: the
  N32G43x has the STM32L4-style layout (PMODE/POTYPE/SR/PUPD/PID/POD/PBSC/…/AFL/AFH). Use the
  **N32G432xx** SDK (NationsTechCoreLib), not the G45x one.
- Stock flash layout: IAP bootloader at `0x08000000` (10 KB), application at `0x08002800`
  (21,788 bytes, the same size as the `.upg` update file's image). Stock ships with **RDP level 1**.

## Debug header (SWD)
A 5-pad header next to the MCU. Pad 5 is square.

| pad | signal | to a Pico running debugprobe |
|---|---|---|
| 1 | NRST | GP1 (optional, but needed for a clean reset after flashing) |
| 2 | SWDIO | GP3 |
| 3 | GND | GND |
| 4 | SWCLK | GP2 |
| 5 (square) | 3V3 | **leave unconnected**, power the box from 12 V |

If the probe can't connect, swap the two data wires. Solder thin wires, or better a small header,
so future updates are plug-in.

## Pin map (read from the running stock firmware's registers)
| Function | Pin | Notes |
|---|---|---|
| UART to the radio | PA9 TX / PA10 RX, USART1 AF4 | 19200 8N1, the radio's `/dev/ttyS2` |
| CAN (MS-CAN, 125 kbit/s) | PA11 RX / PA12 TX, AF1 | one transceiver |
| Steering-wheel ladder 1 | **PA3 = ADC channel 4** | the factory wire "1N" (green on the box harness) |
| Steering-wheel ladder 2 | PB1 = ADC channel 10 | second input, unused on this car (idles ~3.28 V) |
| Outputs stock drives high | PA2, PA4, PA6, PB13, PC13 | one is likely the CAN transceiver enable; we copy them all |
| Outputs stock drives low | PB0, PB12 | |
| SPI1 | PA5 / PA7 (AF0), PA6 output | purpose unknown, unused by our firmware |

Stock clocks: HSE 24 MHz → PLL 36 MHz, APB1 18 MHz, APB2 2.25 MHz. Ours: HSE 24 MHz direct.
A full read-only register dump of the stock firmware is in `stock-backup/stock-register-snapshot-20261213.txt`.

## Power
The box is on **switched** power: 0 V when the radio is off. It cold-boots every time the radio
powers up, so there is no sleep mode to worry about, and it can't send anything at power-off.

## Wiring (Mazda 6 GH, radio without Bluetooth steering buttons)
| Box harness wire | Car side |
|---|---|
| green (single) | factory radio connector **1N** (W/B) = steering ladder, switch side G |
| purple pair | MS-CAN H/L (factory 1O GY/R, 1Q L/R) |
| white pair | to the radio (the UART) |
| red / black | power / ground |

## Steering-wheel ladder
The wheel buttons are a resistor ladder (not on CAN). The box pulls the wire up with **~1 kΩ to
3.3 V** (the MCU rail, so readings are ratiometric) and the ADC reads the divider.

| Button | Ω (service manual nominal) | measured Ω | volts at the box | 12-bit count | window (count <) | code to the radio |
|---|---|---|---|---|---|---|
| Vol − | 53.6 | 55.3 | 0.173 | ~215 | 336 | `0x15` |
| Vol + | 146.7 | 148.2 | 0.429 | ~532 | 716 | `0x14` |
| Seek up | 300.7 | 302.2 | 0.772 | ~958 | 1200 | `0x13` |
| Seek down | 561.7 | 563.1 | 1.200 | ~1489 | 1781 | `0x12` |
| **MODE** | 1036.7 | 1038 | 1.698 | ~2107 | 2435 | **`0x11`** (stock drops it) |
| Mute | 2036.7 | 2036 | 2.234 | ~2772 | 3128 | `0x16` |
| released | 5046.7 | 5055 | 2.778 | ~3447 | else | `0x00` |

Window edges are the geometric middle between neighbouring buttons. Below ~100 counts = wiring fault.
The stock firmware never sends MODE even though the voltage is clean; that's why this project started.
