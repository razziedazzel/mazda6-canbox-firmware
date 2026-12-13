#include "raise.h"

#include <string.h>

void raise_rx_init(raise_rx_t *rx) { memset(rx, 0, sizeof(*rx)); }

uint8_t raise_sum(const uint8_t *frame, uint8_t frame_len)
{
    /* LEN + CMD + DATA = bytes 1 .. frame_len-2 */
    uint8_t s = 0;
    for (uint8_t i = 1; i + 1 < frame_len; i++) s = (uint8_t)(s + frame[i]);
    return s;
}

uint8_t raise_build(uint8_t *out, uint8_t hdr, uint8_t cmd, const uint8_t *data, uint8_t n)
{
    uint8_t len = (uint8_t)(n + 3); /* LEN, CMD, data, SUM */
    out[0] = hdr;
    out[1] = len;
    out[2] = cmd;
    for (uint8_t i = 0; i < n; i++) out[3 + i] = data[i];
    out[3 + n] = raise_sum(out, (uint8_t)(n + 4));
    return (uint8_t)(n + 4);
}

static int is_hdr(uint8_t b) { return b == RAISE_HDR_FD || b == RAISE_HDR_FC; }

/* After a bad frame, look inside what we collected for the next header and restart from it,
 * so one corrupted byte does not also swallow the frame that follows. */
static void resync(raise_rx_t *rx)
{
    for (uint8_t i = 1; i < rx->n; i++) {
        if (is_hdr(rx->buf[i])) {
            memmove(rx->buf, rx->buf + i, (size_t)(rx->n - i));
            rx->n = (uint8_t)(rx->n - i);
            return;
        }
    }
    rx->n = 0;
}

uint8_t raise_rx_byte(raise_rx_t *rx, uint8_t b, uint8_t *out)
{
    if (rx->n == 0 && !is_hdr(b)) return 0; /* hunting for a header */
    rx->buf[rx->n++] = b;

    for (;;) {
        if (rx->n < 2) return 0;
        uint8_t len = rx->buf[1];
        if (len < 3 || len + 1 > RAISE_MAX_FRAME) { /* LEN, CMD, SUM at minimum */
            rx->bad_len++;
            resync(rx);
            continue;
        }
        if (rx->n < len + 1) return 0; /* need more bytes */
        uint8_t flen = (uint8_t)(len + 1);
        if (raise_sum(rx->buf, flen) == rx->buf[flen - 1]) {
            memcpy(out, rx->buf, flen);
            /* keep anything after this frame (cannot happen byte-by-byte, but be safe) */
            uint8_t rest = (uint8_t)(rx->n - flen);
            memmove(rx->buf, rx->buf + flen, rest);
            rx->n = rest;
            return flen;
        }
        rx->bad_sum++;
        resync(rx);
        /* loop: the resynced buffer may already hold a complete frame */
    }
}
