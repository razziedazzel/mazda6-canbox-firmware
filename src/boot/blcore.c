#include "blcore.h"

#include <string.h>

#include "crc32.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void send_ev(uint8_t ev, uint8_t p1, uint8_t p2, uint8_t p3, uint8_t p4)
{
    uint8_t p[6] = {0x06, ev, p1, p2, p3, p4}, f[12];
    uint8_t n = raise_build(f, RAISE_HDR_FC, 0x31, p, 6);
    hal_uart_send(f, n);
}

int bl_vectors_ok(uint32_t sp, uint32_t reset, uint32_t len)
{
    if (sp < RAM_BASE + 0x400u || sp > RAM_END || (sp & 3u)) return 0;
    if (!(reset & 1u)) return 0; /* Thumb bit */
    reset &= ~1u;
    return reset >= APP_BASE + 8u && reset < APP_BASE + len;
}

int bl_app_valid(void)
{
    app_rec_t r;
    memcpy(&r, bl_flash_ptr(APP_REC_ADDR), sizeof r);
    if (r.magic != APP_REC_MAGIC || r.ncrc != ~r.crc) return 0;
    if (r.len < 8u || r.len > APP_MAX_SIZE || (r.len & 3u)) return 0;
    const uint8_t *app = bl_flash_ptr(APP_BASE);
    uint32_t v[2];
    memcpy(v, app, 8);
    if (!bl_vectors_ok(v[0], v[1], r.len)) return 0;
    return crc32_update(0, app, r.len) == r.crc;
}

static void hello(bl_t *b) { send_ev(BL_EV_HELLO, BL_VERSION, b->reason, (uint8_t)bl_app_valid(), b->last_err); }

void bl_init(bl_t *b, uint8_t reason, uint32_t now)
{
    memset(b, 0, sizeof *b);
    b->reason = reason;
    b->page = -1;
    b->next_hello = now;
    b->next_hb = now + BL_HEARTBEAT_MS;
    b->last_cmd_at = now;
    raise_rx_init(&b->rx);
}

static uint8_t commit(bl_t *b, uint8_t pg, uint32_t crc)
{
    if (!b->started) return BL_ERR_NOT_STARTED;
    if (pg >= APP_MAX_PAGES) return BL_ERR_RANGE;
    if (b->page != pg) return BL_ERR_MISSING;
    for (unsigned i = 0; i < sizeof b->have; i++)
        if (b->have[i] != 0xFF) return BL_ERR_MISSING;
    if (crc32_update(0, (const uint8_t *)b->buf, FLASH_PAGE_SIZE) != crc) return BL_ERR_CRC;
    uint32_t addr = APP_BASE + (uint32_t)pg * FLASH_PAGE_SIZE;
    if (!bl_flash_erase(addr)) return BL_ERR_ERASE;
    if (!bl_flash_write(addr, b->buf, FLASH_PAGE_SIZE / 4) || memcmp(bl_flash_ptr(addr), b->buf, FLASH_PAGE_SIZE) != 0)
        return BL_ERR_PROGRAM;
    return BL_ERR_NONE;
}

static uint8_t finish(bl_t *b, uint32_t len, uint32_t crc)
{
    if (!b->started) return BL_ERR_NOT_STARTED;
    if (len < 8u || len > APP_MAX_SIZE || (len & 3u)) return BL_ERR_RANGE;
    const uint8_t *app = bl_flash_ptr(APP_BASE);
    uint32_t v[2];
    memcpy(v, app, 8);
    if (!bl_vectors_ok(v[0], v[1], len)) return BL_ERR_VECTORS;
    if (crc32_update(0, app, len) != crc) return BL_ERR_CRC;
    app_rec_t r = {APP_REC_MAGIC, len, crc, ~crc};
    if (!bl_flash_erase(APP_REC_ADDR)) return BL_ERR_ERASE;
    if (!bl_flash_write(APP_REC_ADDR, (const uint32_t *)&r, sizeof r / 4) || !bl_app_valid()) return BL_ERR_PROGRAM;
    return BL_ERR_NONE;
}

static void set_reboot(bl_t *b, uint32_t at) { b->reboot_at = at ? at : 1; }

static void handle(bl_t *b, const uint8_t *f, uint8_t n, uint32_t now)
{
    if (f[0] != RAISE_HDR_FD || n < 5 || f[2] != 0x31) return; /* everything else (time, text, ...) ignored */
    const uint8_t *d = f + 3;
    uint8_t dn = (uint8_t)(n - 4);
    switch (d[0]) {
    case 0x0F:
        if (dn >= 5 && !memcmp(d + 1, "BOOT", 4)) { b->last_cmd_at = now; hello(b); }
        break;
    case 0x13: /* START */
        b->last_cmd_at = now;
        if (!bl_flash_erase(APP_REC_ADDR)) {
            b->last_err = BL_ERR_ERASE;
            send_ev(BL_EV_DONE_ERR, 0, BL_ERR_ERASE, 0, 0);
            break;
        }
        b->started = 1;
        b->page = -1;
        b->last_err = 0;
        send_ev(BL_EV_STARTED, APP_MAX_PAGES, FLASH_PAGE_SIZE >> 8, BL_VERSION, 0);
        break;
    case 0x10: { /* data PG OFH OFL d.. */
        b->last_cmd_at = now;
        if (dn < 4 + 4) break;
        uint8_t pg = d[1];
        uint32_t off = (uint32_t)d[2] << 8 | d[3], len = (uint32_t)dn - 4u;
        if ((len & 3u) || (off & 3u) || off + len > FLASH_PAGE_SIZE || pg >= APP_MAX_PAGES) break;
        if (b->page != pg) {
            memset(b->buf, 0xFF, sizeof b->buf);
            memset(b->have, 0, sizeof b->have);
            b->page = pg;
        }
        memcpy((uint8_t *)b->buf + off, d + 4, len);
        for (uint32_t w = off / 4; w < (off + len) / 4; w++) b->have[w >> 3] |= (uint8_t)(1u << (w & 7));
        break;
    }
    case 0x11: /* COMMIT PG CRC */
        b->last_cmd_at = now;
        if (dn >= 6) {
            uint8_t e = commit(b, d[1], be32(d + 2));
            if (e) {
                b->last_err = e;
                b->page_errs++;
                send_ev(BL_EV_PAGE_ERR, d[1], e, 0, 0);
            } else {
                b->pages_ok++;
                send_ev(BL_EV_PAGE_OK, d[1], 0, 0, 0);
            }
        }
        break;
    case 0x12: /* FINISH LEN CRC */
        b->last_cmd_at = now;
        if (dn >= 9) {
            uint32_t len = be32(d + 1);
            uint8_t e = finish(b, len, be32(d + 5));
            b->last_err = e;
            if (e) {
                send_ev(BL_EV_DONE_ERR, 0, e, 0, 0);
            } else {
                send_ev(BL_EV_DONE, (uint8_t)(len >> 16), (uint8_t)(len >> 8), 0, 0);
                set_reboot(b, now + BL_REBOOT_DELAY_MS);
            }
        }
        break;
    case 0x14: /* REBOOT */
        set_reboot(b, now + 1);
        break;
    default:
        break;
    }
}

void bl_on_uart_byte(bl_t *b, uint8_t c, uint32_t now)
{
    uint8_t n = raise_rx_byte(&b->rx, c, b->frame);
    if (n) handle(b, b->frame, n, now);
}

void bl_tick(bl_t *b, uint32_t now)
{
    if ((int32_t)(now - b->next_hello) >= 0) {
        b->next_hello = now + BL_HELLO_MS;
        hello(b);
    }
    if ((int32_t)(now - b->next_hb) >= 0) { /* the stock box heartbeat, so the radio sees a box */
        static const uint8_t z[8] = {0};
        uint8_t f[12];
        hal_uart_send(f, raise_build(f, RAISE_HDR_FC, 0x40, z, 8));
        b->next_hb = now + BL_HEARTBEAT_MS;
    }
    /* entered on the app's request but nothing happened: go back to the (still valid) app */
    if (b->reason == BL_STAY_REQUEST && !b->started && !b->reboot_at && (uint32_t)(now - b->last_cmd_at) >= BL_IDLE_BACK_MS)
        set_reboot(b, now);
}
