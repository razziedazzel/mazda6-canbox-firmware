#include "mazda.h"

#include <string.h>

void mz_build_disp(const char text[MZ_TEXT_LEN], uint8_t left[8], uint8_t right[8])
{
    left[0] = 0xC0;
    for (int i = 0; i < 7; i++) left[1 + i] = (uint8_t)text[i];
    right[0] = 0x87;
    for (int i = 0; i < 5; i++) right[1 + i] = (uint8_t)text[7 + i];
    right[6] = 0x20;
    right[7] = 0x20;
}

void mz_build_292(uint8_t d[8])
{
    memset(d, 0, 8);
    d[4] = 0x20;
}

void mz_build_buttons(uint8_t bits, uint8_t d[8])
{
    memset(d, 0, 8);
    d[0] = 0x80;
    if (bits & MZ_BTN_CLOCK) {
        d[4] |= 0x10;
        d[7] |= 0x04;
    }
    if (bits & MZ_BTN_HOUR) d[7] |= 0x10;
    if (bits & MZ_BTN_MINUTE) d[7] |= 0x08;
}

void mz_set_text(char text[MZ_TEXT_LEN], const uint8_t *src, uint8_t n)
{
    for (int i = 0; i < MZ_TEXT_LEN; i++) {
        uint8_t c = (i < n) ? src[i] : ' ';
        /* 0x1C-0x1F are the display's arrow glyphs (-> <- up down, one cell each): keep them. Other control
         * bytes become spaces. (v0.4 turned the arrows into spaces: nav turns showed a blank arrow cell.) */
        text[i] = (char)((c < 0x20 && (c < 0x1C)) ? ' ' : c);
    }
}

int mz_parse_engine(const uint8_t *d, uint8_t len, mz_engine_t *out)
{
    if (len < 5) return 0;
    out->speed_raw = d[0];
    out->rpm_raw = (uint16_t)((d[2] << 8) | d[3]);
    out->coolant = d[4];
    return 1;
}

int mz_parse_reverse(const uint8_t *d, uint8_t len)
{
    if (len < 3) return -1;
    return (d[2] & 0x80) ? 1 : 0;
}
