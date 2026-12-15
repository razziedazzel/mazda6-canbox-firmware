/*
 * PC tests for the bootloader protocol (src/boot/blcore.c) against a simulated 64 KB flash.
 * Build + run: make test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blcore.h"
#include "crc32.h"

static int fails, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) {                                                           \
            fails++;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);               \
        }                                                                     \
    } while (0)

/* ---- simulated flash 0x08000000..0x0800FFFF ---- */
static uint8_t flash[0x10000];
static int erases, fail_erase_at = -1, corrupt_write;
#define F(a) (flash + ((a) - 0x08000000u))
const uint8_t *bl_flash_ptr(uint32_t a) { return F(a); }
int bl_flash_erase(uint32_t a)
{
    if (a < APP_BASE || a >= SETTINGS_PAGE || (a & 0x7FF)) return 0; /* same guard as the board */
    if (fail_erase_at >= 0 && erases++ == fail_erase_at) return 0;
    memset(F(a), 0xFF, FLASH_PAGE_SIZE);
    return 1;
}
int bl_flash_write(uint32_t a, const uint32_t *w, uint32_t n)
{
    if (a < APP_BASE || a + 4 * n > SETTINGS_PAGE) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t cur;
        memcpy(&cur, F(a + 4 * i), 4);
        cur &= w[i]; /* NOR flash: bits only go 1 -> 0 */
        if (corrupt_write && i == 5) cur ^= 0x10;
        memcpy(F(a + 4 * i), &cur, 4);
    }
    return 1;
}

static uint8_t out[100000];
static int out_n;
void hal_uart_send(const uint8_t *d, uint8_t n)
{
    for (int i = 0; i < n && out_n < (int)sizeof out; i++) out[out_n++] = d[i];
}

/* ---- the radio side ---- */
static uint32_t now;
static bl_t bl;
static void send(const uint8_t *data, uint8_t n)
{
    uint8_t f[RAISE_MAX_FRAME];
    uint8_t len = raise_build(f, 0xFD, 0x31, data, n);
    CHECK(len <= RAISE_MAX_FRAME);
    for (int i = 0; i < len; i++) bl_on_uart_byte(&bl, f[i], now);
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* last FC 09 31 06 event in out[]: returns EV, fills p[1..4] */
static int last_ev(uint8_t p[5])
{
    for (int i = out_n - 10; i >= 0; i--)
        if (out[i] == 0xFC && out[i + 1] == 0x09 && out[i + 2] == 0x31 && out[i + 3] == 0x06) {
            memcpy(p, out + i + 4, 5);
            return out[i + 4];
        }
    return -1;
}
static int count_ev(int ev)
{
    int c = 0;
    for (int i = 0; i + 10 <= out_n; i++)
        if (out[i] == 0xFC && out[i + 1] == 0x09 && out[i + 2] == 0x31 && out[i + 3] == 0x06 && out[i + 4] == ev) c++;
    return c;
}

static uint8_t image[APP_MAX_SIZE];
static uint32_t make_image(uint32_t len, uint32_t seed)
{
    memset(image, 0xFF, sizeof image); /* the radio pads the last page with 0xFF */
    srand(seed);
    for (uint32_t i = 0; i < len; i++) image[i] = (uint8_t)rand();
    uint32_t sp = 0x20007FF0, rst = APP_BASE + 0x101;
    memcpy(image, &sp, 4);
    memcpy(image + 4, &rst, 4);
    return len;
}

static void send_page(int pg, int chunk, int skip_off)
{
    for (int off = 0; off < (int)FLASH_PAGE_SIZE; off += chunk) {
        if (off == skip_off) continue;
        uint8_t d[4 + 32];
        d[0] = 0x10; d[1] = (uint8_t)pg; d[2] = (uint8_t)(off >> 8); d[3] = (uint8_t)off;
        uint8_t pagebuf[FLASH_PAGE_SIZE];
        memset(pagebuf, 0xFF, sizeof pagebuf);
        uint32_t base = (uint32_t)pg * FLASH_PAGE_SIZE;
        for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) if (base + i < APP_MAX_SIZE) pagebuf[i] = image[base + i];
        memcpy(d + 4, pagebuf + off, (size_t)chunk);
        send(d, (uint8_t)(4 + chunk));
    }
}
static uint32_t page_crc(int pg, uint32_t len)
{
    uint8_t pagebuf[FLASH_PAGE_SIZE];
    memset(pagebuf, 0xFF, sizeof pagebuf);
    uint32_t base = (uint32_t)pg * FLASH_PAGE_SIZE;
    for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) if (base + i < len) pagebuf[i] = image[base + i];
    return crc32_update(0, pagebuf, FLASH_PAGE_SIZE);
}
static void commit(int pg, uint32_t crc)
{
    uint8_t d[6] = {0x11, (uint8_t)pg};
    be32(d + 2, crc);
    send(d, 6);
}
static void finish(uint32_t len, uint32_t crc)
{
    uint8_t d[9] = {0x12};
    be32(d + 1, len);
    be32(d + 5, crc);
    send(d, 9);
}
static void start(void) { uint8_t d = 0x13; send(&d, 1); }

/* full update as the radio does it; returns 1 if every step was acked */
static int update(uint32_t len, int chunk)
{
    uint8_t p[5];
    for (uint32_t i = len; i < APP_MAX_SIZE; i++) image[i] = 0xFF;
    start();
    if (last_ev(p) != BL_EV_STARTED) return 0;
    int pages = (int)((len + FLASH_PAGE_SIZE - 1) / FLASH_PAGE_SIZE);
    for (int pg = 0; pg < pages; pg++) {
        send_page(pg, chunk, -1);
        commit(pg, page_crc(pg, len));
        if (last_ev(p) != BL_EV_PAGE_OK || p[1] != pg) return 0;
    }
    finish(len, crc32_update(0, image, len));
    return last_ev(p) == BL_EV_DONE;
}

static void reset_all(void)
{
    memset(flash, 0xFF, sizeof flash);
    out_n = 0;
    now = 1000;
    erases = 0;
    fail_erase_at = -1;
    corrupt_write = 0;
}

int main(void)
{
    uint8_t p[5];
    /* CRC-32 matches zlib / java.util.zip */
    CHECK(crc32_update(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u);
    CHECK(crc32_update(crc32_update(0, (const uint8_t *)"1234", 4), (const uint8_t *)"56789", 5) == 0xCBF43926u);

    /* empty chip: no app; hello says so */
    reset_all();
    CHECK(!bl_app_valid());
    bl_init(&bl, BL_STAY_NO_APP, now);
    bl_tick(&bl, now);
    CHECK(last_ev(p) == BL_EV_HELLO && p[1] == BL_VERSION && p[2] == BL_STAY_NO_APP && p[3] == 0);

    /* full update: 9,999-byte image padded to 10,000, 32-byte chunks */
    uint32_t len = make_image(10000, 1);
    CHECK(update(len, 32));
    CHECK(bl_app_valid());
    CHECK(memcmp(F(APP_BASE), image, len) == 0);
    CHECK(bl.reboot_at == now + BL_REBOOT_DELAY_MS);
    bl_tick(&bl, now + 1001);
    CHECK(last_ev(p) == BL_EV_HELLO && p[3] == 1);

    /* settings page + bootloader area never touched */
    CHECK(F(SETTINGS_PAGE)[0] == 0xFF && F(BL_BASE)[0] == 0xFF);

    /* 16-byte chunks + chunks in any order + foreign radio frames in between */
    reset_all();
    bl_init(&bl, BL_STAY_REQUEST, now);
    len = make_image(4096 + 64, 2);
    {
        uint8_t txt[16] = {0xFD, 0x0F, 0x07, 'H', 'e', 'l', 'l', 'o', ' ', ' ', ' ', ' ', ' ', ' ', ' ', 0};
        uint8_t s = 0;
        for (int i = 1; i < 15; i++) s = (uint8_t)(s + txt[i]);
        txt[15] = s;
        for (int i = 0; i < 16; i++) bl_on_uart_byte(&bl, txt[i], now);
    }
    CHECK(update(len, 16));
    CHECK(bl_app_valid());

    /* a missing chunk is refused, the resend completes it */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(3000, 3);
    start();
    send_page(0, 32, 64);
    commit(0, page_crc(0, len));
    CHECK(last_ev(p) == BL_EV_PAGE_ERR && p[1] == 0 && p[2] == BL_ERR_MISSING);
    send_page(0, 32, -1);
    commit(0, page_crc(0, len));
    CHECK(last_ev(p) == BL_EV_PAGE_OK);
    /* wrong page CRC (a corrupted byte in transit) */
    send_page(1, 32, -1);
    commit(1, page_crc(1, len) ^ 1);
    CHECK(last_ev(p) == BL_EV_PAGE_ERR && p[2] == BL_ERR_CRC);
    commit(1, page_crc(1, len));
    CHECK(last_ev(p) == BL_EV_PAGE_OK);
    /* wrong image CRC: no record, still invalid */
    finish(len, crc32_update(0, image, len) ^ 1);
    CHECK(last_ev(p) == BL_EV_DONE_ERR && p[2] == BL_ERR_CRC && !bl_app_valid() && !bl.reboot_at);
    finish(len, crc32_update(0, image, len));
    CHECK(last_ev(p) == BL_EV_DONE && bl_app_valid());

    /* commit without START is refused (an old app stays valid until START) */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(2048, 4);
    send_page(0, 32, -1);
    commit(0, page_crc(0, len));
    CHECK(last_ev(p) == BL_EV_PAGE_ERR && p[2] == BL_ERR_NOT_STARTED);
    CHECK(F(APP_BASE)[0] == 0xFF);

    /* page / length out of range */
    start();
    commit(APP_MAX_PAGES, 0);
    CHECK(last_ev(p) == BL_EV_PAGE_ERR && p[2] == BL_ERR_RANGE);
    finish(APP_MAX_SIZE + 4, 0);
    CHECK(last_ev(p) == BL_EV_DONE_ERR && p[2] == BL_ERR_RANGE);

    /* an image that is not an app (bootloader-linked vectors) is refused */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(2048, 5);
    {
        uint32_t rst = 0x08000101;
        memcpy(image + 4, &rst, 4);
    }
    start();
    send_page(0, 32, -1);
    commit(0, page_crc(0, len));
    finish(len, crc32_update(0, image, len));
    CHECK(last_ev(p) == BL_EV_DONE_ERR && p[2] == BL_ERR_VECTORS && !bl_app_valid());

    /* flash program error is reported */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(2048, 6);
    start();
    corrupt_write = 1;
    send_page(0, 32, -1);
    commit(0, page_crc(0, len));
    CHECK(last_ev(p) == BL_EV_PAGE_ERR && p[2] == BL_ERR_PROGRAM);
    corrupt_write = 0;

    /* START invalidates the old app; an interrupted update leaves no valid app */
    reset_all();
    bl_init(&bl, BL_STAY_REQUEST, now);
    len = make_image(6000, 7);
    CHECK(update(len, 32) && bl_app_valid());
    bl_init(&bl, BL_STAY_REQUEST, now);
    start();
    CHECK(!bl_app_valid());
    send_page(0, 32, -1);
    commit(0, page_crc(0, len));
    CHECK(!bl_app_valid()); /* power lost here -> bootloader stays at the next start */

    /* flash corruption after install is caught by the CRC */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(5000, 8);
    CHECK(update(len, 32) && bl_app_valid());
    F(APP_BASE + 4000)[0] ^= 0x01;
    CHECK(!bl_app_valid());

    /* entered on request, nothing done: back to the app after 60 s; not when started */
    reset_all();
    bl_init(&bl, BL_STAY_REQUEST, now);
    bl_tick(&bl, now + BL_IDLE_BACK_MS - 1);
    CHECK(!bl.reboot_at);
    bl_tick(&bl, now + BL_IDLE_BACK_MS);
    CHECK(bl.reboot_at);
    bl_init(&bl, BL_STAY_REQUEST, now);
    start();
    bl_tick(&bl, now + 10 * BL_IDLE_BACK_MS);
    CHECK(!bl.reboot_at);
    bl_init(&bl, BL_STAY_NO_APP, now);
    bl_tick(&bl, now + 10 * BL_IDLE_BACK_MS);
    CHECK(!bl.reboot_at);

    /* hello on request + REBOOT command + heartbeat */
    out_n = 0;
    {
        uint8_t d[5] = {0x0F, 'B', 'O', 'O', 'T'};
        send(d, 5);
    }
    CHECK(count_ev(BL_EV_HELLO) == 1);
    {
        uint8_t d = 0x14;
        send(&d, 1);
    }
    CHECK(bl.reboot_at);
    out_n = 0;
    bl_init(&bl, BL_STAY_NO_APP, 0);
    for (uint32_t t = 0; t <= 6000; t++) bl_tick(&bl, t);
    CHECK(count_ev(BL_EV_HELLO) == 7);
    {
        int hb = 0;
        for (int i = 0; i + 12 <= out_n; i++) if (out[i] == 0xFC && out[i + 1] == 0x0B && out[i + 2] == 0x40) hb++;
        CHECK(hb == 1);
    }

    /* largest image */
    reset_all();
    bl_init(&bl, BL_STAY_NO_APP, now);
    len = make_image(APP_MAX_SIZE, 9);
    CHECK(update(len, 32) && bl_app_valid());
    CHECK(F(SETTINGS_PAGE)[0] == 0xFF);

    printf("%s: %d/%d checks passed\n", fails ? "FAILED" : "OK", checks - fails, checks);
    return fails ? 1 : 0;
}
