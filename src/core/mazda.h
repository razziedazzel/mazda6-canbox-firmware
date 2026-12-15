/*
 * Mazda 6 GH (2010, US) low-speed CAN (MS-CAN, 125 kbit/s, "can1") as seen from the audio slot.
 *
 * What the stock box transmits (captured 2026-12-13, box unplugged vs plugged; PORT-NOTES.md):
 *   exactly four IDs, each every 100 ms, order 290 -> 291 -> 292 -> 28F:
 *   0x290  C0 + 7 ASCII              left 7 characters of the 12-character center display
 *   0x291  87 + 5 ASCII + 20 20      right 5 characters (box pads bytes 6-7 with 0x20)
 *   0x292  00 00 00 00 20 00 00 00   constant
 *   0x28F  80 00 00 00 00 00 00 00   idle; clock buttons held:  CLOCK b4|=10 b7|=04,
 *                                    HOUR b7|=10, MINUTE b7|=08
 *   Without these frames the center display freezes (clock stops updating).
 *
 *   0x28F also carries the AUDIO ICONS (found 2026-12-14 with the icon scan, owner reading the display):
 *     b0: 01 AF, 02 RDM, 04 RPT, 10 ST, 40 DISC IN        (b0 80 = the idle bit the box always sends)
 *     b1: 10 AUTO-M, 20 TP, 40 TA, 80 PTY
 *     b3: 20 a small ':' mark between text cells
 *     b4: 01 telephone, 02 = DISPLAY TEST (every segment lit, text blanked: never set it)   (b4 10 = CLOCK button)
 *     b7: 20 CAT, 40 music note                           (b7 04/08/10 = CLOCK/MINUTE/HOUR buttons)
 *   Other scanned bits of 0x28F/0x290/0x291/0x292 showed nothing.
 *
 * What we read:
 *   0x423  b2-3 BE16 = RPM x 4 (rpm = raw * 0.25), b4 = coolant + 40 (degC), b0 = speed echo
 *   0x39E  b2 bit7 = reverse (can1 copy of the BCM frame; layout differs from can0)
 *   0x728  cluster diagnostic replies (TPMS), see tpms.h
 *   0x401  b0 = 0x04 one-frame pulse = the display acknowledging a clock HOUR/MINUTE step
 */
#ifndef MAZDA_H
#define MAZDA_H

#include <stdint.h>

#define MZ_ID_DISP_L 0x290
#define MZ_ID_DISP_R 0x291
#define MZ_ID_STATUS_292 0x292
#define MZ_ID_BUTTONS 0x28F
#define MZ_ID_ENGINE 0x423
#define MZ_ID_BODY 0x39E
#define MZ_ID_CLOCK_ACK 0x401

#define MZ_TEXT_LEN 12

/* Radio clock-button bits as sent in FD 05 06 <KK> 00 */
#define MZ_BTN_CLOCK 0x20
#define MZ_BTN_HOUR 0x40
#define MZ_BTN_MINUTE 0x80

void mz_build_disp(const char text[MZ_TEXT_LEN], uint8_t left[8], uint8_t right[8]);
void mz_build_292(uint8_t d[8]);
void mz_build_buttons(uint8_t radio_btn_bits, uint8_t d[8]);

/* Copy radio text into a display buffer: exactly 12 chars, control bytes below 0x1C become spaces.
 * Arrows 0x1C-0x1F and bytes >= 0x20 are kept as-is (the display also shows a degree sign and four arrows). */
void mz_set_text(char text[MZ_TEXT_LEN], const uint8_t *src, uint8_t n);

typedef struct {
    uint16_t rpm_raw;  /* rpm * 4 */
    uint8_t coolant;   /* degC + 40 */
    uint8_t speed_raw; /* 0x423 b0 (speed echo, scale not pinned) */
} mz_engine_t;

int mz_parse_engine(const uint8_t *d, uint8_t len, mz_engine_t *out); /* 1 if parsed */
int mz_parse_reverse(const uint8_t *d, uint8_t len);                 /* 0/1, -1 if short */

#endif
