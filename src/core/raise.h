/*
 * Raise "Mazda" box <-> radio serial framing (19200 8N1 on the box's white pair).
 *
 *   HDR LEN CMD DATA... SUM
 *   HDR = 0xFD (radio->box commands, box->radio info) or 0xFC (box->radio keys/status)
 *   LEN = number of bytes after HDR, counting LEN itself and SUM  (frame size = LEN + 1)
 *   SUM = (LEN + CMD + sum(DATA)) & 0xFF
 *
 * Verified against real traffic (PORT-NOTES.md):
 *   FC 04 12 14 2A          key Vol+        FC 0B 40 00x8 4B   heartbeat (every 6 s)
 *   FD 05 85 0E 21 B9       time 14:33      FD 05 06 40 00 4B  clock HOUR button
 *   FD 0F 07 <12 chars> SUM display text
 */
#ifndef RAISE_H
#define RAISE_H

#include <stdint.h>

#define RAISE_HDR_FD 0xFD
#define RAISE_HDR_FC 0xFC
#define RAISE_MAX_FRAME 40 /* longest frame we accept (LEN <= 39) */

typedef struct {
    uint8_t buf[RAISE_MAX_FRAME];
    uint8_t n;          /* bytes collected */
    uint32_t bad_sum;   /* frames dropped for a bad checksum */
    uint32_t bad_len;   /* frames dropped for an impossible LEN */
} raise_rx_t;

void raise_rx_init(raise_rx_t *rx);

/* Feed one received byte. Returns the frame length (>0) when `out` now holds a complete,
 * checksum-valid frame (HDR..SUM), else 0. `out` must hold RAISE_MAX_FRAME bytes. */
uint8_t raise_rx_byte(raise_rx_t *rx, uint8_t b, uint8_t *out);

/* Build HDR, LEN, CMD, data[0..n-1], SUM into out. Returns the frame length (n + 4). */
uint8_t raise_build(uint8_t *out, uint8_t hdr, uint8_t cmd, const uint8_t *data, uint8_t n);

uint8_t raise_sum(const uint8_t *frame, uint8_t frame_len); /* checksum a frame would need */

#endif
