/*
 * New data the stock box never sent, carried to the radio in one frame shape that the radio's
 * stock software passes through untouched:
 *
 *   FC 09 31 TYPE P0 P1 P2 P3 P4 SUM          (10 bytes)
 *
 * Why this shape (decompiled FlyCarService / Car.apk, PORT-NOTES "Radio-side data channel"):
 *   - Mazda CarDataHandler.isProtocolValid accepts cmd 0x31 with LEN 9.
 *   - The stock Car app's handleData only acts on FD frames (FD 09 31 = audio settings, any
 *     other FD = A/C popup!) -> we must never send FD; FC 09 31 is ignored by it.
 *   - Not a key (0x12), radar (0x32) or ESP (0x29) frame, so it reaches
 *     ICarServiceInterface.registerCarDataListener() callbacks raw. A small radio app binds that.
 *   - The stock splitter assumes 5-byte frames when a read chunk starts with FD; we only ever
 *     send FC, and each frame is written on its own with an idle gap.
 *
 * TYPE values (P0..P4 meaning):
 */
#ifndef REPORT_H
#define REPORT_H

#include <stdint.h>

#define RPT_CMD 0x31
#define RPT_ENGINE 0x01  /* rpm_hi rpm_lo (rpm x4), coolant (+40 degC), speed_raw, flags(b0 reverse) */
#define RPT_TPMS_P 0x02  /* psi x5 for slots 1..4, P4 = fresh mask (bit per slot) */
#define RPT_TPMS_T 0x03  /* degC+50 for slots 1..4, P4 = fresh mask */
#define RPT_STATUS 0x04  /* fw_major fw_minor, status bits (01 CAN rx, 02 engine, 04 TPMS on, 08 ladder fault, 10 welcome on), swc_adc_hi, swc_adc_lo */
#define RPT_KEY 0x05     /* box-only key gestures: P0 = 01 Mute held (>= 0.8 s; no mute sent),
                            02 MODE held (>= 0.8 s, v0.10; no MODE key sent) */
#define RPT_PROBE 0x7E   /* bring-up build only: ch, adc_hi, adc_lo, 0, 0 */

/* Builds the 10-byte frame into out; returns 10. */
uint8_t report_build(uint8_t *out, uint8_t type, const uint8_t p[5]);

#endif
