/*
 * PC tests for the portable core. Build + run: make test
 * Expected bytes come from the stock box captured on 2026-12-13
 * (CAN captures of the stock box on the car, 2026-12-13) and the radio's Car log.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/app.h"
#include "../src/core/hal.h"
#include "../src/core/mazda.h"
#include "../src/core/raise.h"
#include "../src/core/report.h"
#include "../src/core/swc.h"
#include "../src/core/tpms.h"

static int fails, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) {                                                           \
            fails++;                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);               \
        }                                                                     \
    } while (0)

static int hexeq(const uint8_t *d, int n, const char *hex)
{
    for (int i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(hex + 2 * i, "%2x", &v) != 1 || v != d[i]) return 0;
    }
    return (int)strlen(hex) == 2 * n;
}

/* ---- mock HAL ---- */
typedef struct { uint32_t t; uint16_t id; uint8_t d[8]; } canlog_t;
static canlog_t can_out[20000];
static int can_n;
static uint8_t uart_out[20000];
static int uart_n;
static uint32_t now_ms;
static int can_busy; /* simulate full mailboxes */

uint32_t hal_ms(void) { return now_ms; }
int hal_can_send(uint16_t id, const uint8_t *d, uint8_t len)
{
    if (can_busy) return 0;
    if (can_n < (int)(sizeof can_out / sizeof can_out[0])) {
        can_out[can_n].t = now_ms;
        can_out[can_n].id = id;
        memcpy(can_out[can_n].d, d, len);
        can_n++;
    }
    return 1;
}
void hal_uart_send(const uint8_t *d, uint8_t n)
{
    for (int i = 0; i < n && uart_n < (int)sizeof uart_out; i++) uart_out[uart_n++] = d[i];
}
static uint8_t settings_store[256];
static int settings_writes;
void hal_settings_load(void *buf, uint16_t n) { memcpy(buf, settings_store, n); }
void hal_settings_save(const void *buf, uint16_t n) { memcpy(settings_store, buf, n); settings_writes++; }
static int boot_requests;
void hal_enter_bootloader(void) { boot_requests++; }
static void reset_io(void) { can_n = uart_n = 0; }

static void run_until(app_t *a, uint32_t t)
{
    while (now_ms < t) {
        now_ms++;
        app_tick(a, now_ms);
    }
}

static void feed_uart(app_t *a, const char *hex)
{
    unsigned v;
    for (const char *p = hex; *p && sscanf(p, "%2x", &v) == 1; p += 2) app_on_uart_byte(a, (uint8_t)v, now_ms);
}

/* Find a box->radio frame in uart_out; returns count found */
static int uart_count(const char *hex)
{
    int n = (int)strlen(hex) / 2, c = 0;
    for (int i = 0; i + n <= uart_n; i++)
        if (hexeq(uart_out + i, n, hex)) c++;
    return c;
}

/* ---- tests ---- */
static void test_raise(void)
{
    uint8_t f[RAISE_MAX_FRAME], out[RAISE_MAX_FRAME];
    uint8_t code = 0x14;
    CHECK(raise_build(f, 0xFC, 0x12, &code, 1) == 5 && hexeq(f, 5, "FC0412142A"));
    code = 0x00;
    raise_build(f, 0xFC, 0x12, &code, 1);
    CHECK(hexeq(f, 5, "FC04120016"));
    uint8_t z[8] = {0};
    CHECK(raise_build(f, 0xFC, 0x40, z, 8) == 12 && hexeq(f, 12, "FC0B4000000000000000004B"));

    /* parser: garbage, a split frame, a bad checksum then a good frame */
    raise_rx_t rx;
    raise_rx_init(&rx);
    const char *s = "0011FFFD0506400050FD050640004BFD058";
    const char *s2 = "50E21B9";
    int got = 0, n;
    unsigned v;
    uint8_t last[RAISE_MAX_FRAME];
    for (const char *p = s; sscanf(p, "%2x", &v) == 1 && p[1]; p += 2)
        if ((n = raise_rx_byte(&rx, (uint8_t)v, out))) { got++; memcpy(last, out, (size_t)n); }
    CHECK(got == 1 && hexeq(last, 6, "FD050640004B")); /* the 0x50-sum frame was rejected */
    CHECK(rx.bad_sum == 1);
    /* finish "FD 05 85 0E 21 B9" (time 14:33) across two chunks: "FD058" + "50E21B9" */
    const char *rest = "850E21B9";
    (void)s2;
    raise_rx_init(&rx);
    got = 0;
    for (const char *p = "FD05"; sscanf(p, "%2x", &v) == 1 && p[1]; p += 2) got += raise_rx_byte(&rx, (uint8_t)v, out) ? 1 : 0;
    for (const char *p = rest; sscanf(p, "%2x", &v) == 1 && p[1]; p += 2)
        if ((n = raise_rx_byte(&rx, (uint8_t)v, out))) { got++; memcpy(last, out, (size_t)n); }
    CHECK(got == 1 && hexeq(last, 6, "FD05850E21B9"));

    /* display text frame from the radio: FD 0F 07 + 12 chars */
    uint8_t txt[12];
    memcpy(txt, "Raise Tech  ", 12);
    n = raise_build(f, 0xFD, 0x07, txt, 12);
    CHECK(n == 16 && f[1] == 0x0F);
    /* a bogus LEN must not stall the parser */
    raise_rx_init(&rx);
    raise_rx_byte(&rx, 0xFC, out);
    raise_rx_byte(&rx, 0xFF, out);
    got = 0;
    for (int i = 0; i < n; i++) got += raise_rx_byte(&rx, f[i], out) ? 1 : 0;
    CHECK(got == 1 && rx.bad_len == 1);
}

static void test_frames(void)
{
    char t[12];
    uint8_t l[8], r[8], d[8];
    mz_set_text(t, (const uint8_t *)"Raise Tech", 10);
    mz_build_disp(t, l, r);
    CHECK(hexeq(l, 8, "C052616973652054")); /* captured */
    CHECK(hexeq(r, 8, "8765636820202020"));
    mz_set_text(t, (const uint8_t *)"\x1c 200 FT\x01\x1e", 10);   /* arrows kept, other control bytes -> space */
    CHECK(t[0] == 0x1C && t[1] == ' ' && t[8] == ' ' && t[9] == 0x1E && t[10] == ' ');
    mz_set_text(t, (const uint8_t *)"", 0);
    mz_build_disp(t, l, r);
    CHECK(hexeq(l, 8, "C020202020202020") && hexeq(r, 8, "8720202020202020"));
    mz_build_292(d);
    CHECK(hexeq(d, 8, "0000000020000000"));
    mz_build_buttons(0, d);
    CHECK(hexeq(d, 8, "8000000000000000"));
    mz_build_buttons(MZ_BTN_CLOCK, d);
    CHECK(hexeq(d, 8, "8000000010000004"));
    mz_build_buttons(MZ_BTN_HOUR, d);
    CHECK(hexeq(d, 8, "8000000000000010"));
    mz_build_buttons(MZ_BTN_MINUTE, d);
    CHECK(hexeq(d, 8, "8000000000000008"));

    mz_engine_t e;
    const uint8_t f423[8] = {0x00, 0x00, 0x0C, 0xE4, 0x7B, 0, 0, 0}; /* 3300 raw = 825 rpm, 83 C */
    CHECK(mz_parse_engine(f423, 8, &e) && e.rpm_raw == 3300 && e.coolant == 0x7B);
    const uint8_t f39e[8] = {0x02, 0x00, 0x82, 0, 0, 0, 0, 0};
    CHECK(mz_parse_reverse(f39e, 8) == 1);
}

static void test_swc_windows(void)
{
    /* nominal counts measured/fitted on 2026-12-13 */
    CHECK(swc_classify(210) == SWC_VOL_DN);
    CHECK(swc_classify(528) == SWC_VOL_UP);
    CHECK(swc_classify(953) == SWC_SEEK_UP);
    CHECK(swc_classify(1481) == SWC_SEEK_DN);
    CHECK(swc_classify(2094) == SWC_MODE);
    CHECK(swc_classify(2755) == SWC_MUTE);
    CHECK(swc_classify(3423) == SWC_NONE);
    CHECK(swc_classify(4095) == SWC_NONE);
    CHECK(swc_classify(20) == SWC_FAULT);

    /* +-5 % pull-up drift must not change any button */
    static const double ohm[] = {55.3, 148.2, 302.2, 563.1, 1038, 2036};
    static const swc_key_t key[] = {SWC_VOL_DN, SWC_VOL_UP, SWC_SEEK_UP, SWC_SEEK_DN, SWC_MODE, SWC_MUTE};
    for (int i = 0; i < 6; i++)
        for (double rp = 991 * 0.95; rp <= 991 * 1.05 + 1; rp += 991 * 0.025) {
            uint16_t c = (uint16_t)(4095.0 * ohm[i] / (ohm[i] + rp));
            CHECK(swc_classify(c) == key[i]);
        }
}

static void test_swc_debounce(void)
{
    swc_t s;
    swc_event_t ev[2];
    swc_init(&s, 1);
    uint32_t t = 0;
    int presses = 0, releases = 0;
    /* swing from released through Mute/MODE windows down to Vol- (RC settling), then hold */
    const uint16_t ramp[] = {3423, 2900, 2100, 1200, 500, 230, 212, 210, 210, 210};
    for (unsigned i = 0; i < sizeof ramp / sizeof ramp[0]; i++, t += 5) {
        uint8_t n = swc_sample(&s, ramp[i], t, ev);
        for (int k = 0; k < n; k++) {
            if (ev[k].type == SWC_EV_PRESS) { presses++; CHECK(ev[k].key == SWC_VOL_DN); }
            else releases++;
        }
    }
    CHECK(presses == 1 && releases == 0);
    /* press confirmed at t=35. Repeats from +400 ms every 150 ms: 435..1335 = 7 by 1.45 s;
     * 1485 (held 1.45 s, still 150) -> 1635, then held >= 1.5 s: every 100 ms 1735..2435 = 10 */
    int rep = 0;
    for (; t < 1450; t += 5) rep += swc_sample(&s, 210, t, ev) == 2;
    CHECK(rep == 7);
    rep = 0;
    for (; t < 2500; t += 5) rep += swc_sample(&s, 210, t, ev) == 2;
    CHECK(rep == 10);
    /* release */
    for (int i = 0; i < 4; i++, t += 5) {
        uint8_t n = swc_sample(&s, 3423, t, ev);
        if (n) { CHECK(n == 1 && ev[0].type == SWC_EV_RELEASE && ev[0].key == SWC_VOL_DN); releases++; }
    }
    CHECK(releases == 1);
    /* MODE never repeats */
    rep = 0;
    for (int i = 0; i < 400; i++, t += 5) rep += swc_sample(&s, 2094, t, ev);
    CHECK(rep == 1);
    /* a single-sample glitch is ignored */
    for (int i = 0; i < 4; i++, t += 5) swc_sample(&s, 3423, t, ev);
    CHECK(swc_sample(&s, 953, t, ev) == 0);
    t += 5;
    CHECK(swc_sample(&s, 3423, t, ev) == 0 && s.stable == SWC_NONE);
}

static void test_tpms(void)
{
    tpms_t t;
    uint8_t d[8];
    tpms_init(&t, 1, 0);
    CHECK(!tpms_poll(&t, 1000, 1, d)); /* waits 3 s after power-on */
    CHECK(!tpms_poll(&t, 3000, 0, d)); /* cluster not alive -> silent */
    CHECK(tpms_poll(&t, 3000, 1, d) && hexeq(d, 8, "03222A0500000000"));
    CHECK(!tpms_poll(&t, 3010, 1, d)); /* one outstanding request at a time */
    const uint8_t pend[8] = {0x03, 0x7F, 0x22, 0x78, 0, 0, 0, 0};
    tpms_on_reply(&t, pend, 8, 3050);
    CHECK(!tpms_poll(&t, 3200, 1, d)); /* pending extended the timeout */
    const uint8_t ok[8] = {0x04, 0x62, 0x2A, 0x05, 196, 0, 0, 0}; /* 39.2 psi */
    tpms_on_reply(&t, ok, 8, 3210);
    CHECK(t.pressure_raw[0] == 196 && t.fresh == 1);
    uint32_t now = 3210;
    int sent = 1;
    while (!t.sweep_done && now < 20000) {
        now += 10;
        if (tpms_poll(&t, now, 1, d)) {
            sent++;
            uint8_t r[8] = {0x04, 0x62, d[2], d[3], (uint8_t)(100 + sent), 0, 0, 0};
            tpms_on_reply(&t, r, 8, now + 20);
        }
    }
    CHECK(sent == 8 && t.fresh == 0xFF && t.temp_raw[3] == 108);
    /* a foreign tester silences us for 30 s */
    tpms_on_foreign_request(&t, now);
    int any = 0;
    for (uint32_t x = now; x < now + 29000; x += 50) any |= tpms_poll(&t, x, 1, d);
    CHECK(!any);
    CHECK(tpms_poll(&t, now + 30001, 1, d));
}

static void test_app(void)
{
    app_config_t cfg = {.tpms_enabled = 1, .volume_repeat = 1};
    now_ms = 0;
    reset_io();
    app_init(&g_app, &cfg, now_ms);
    app_tick(&g_app, now_ms);
    run_until(&g_app, 1000);

    /* first frame immediately with the welcome text, 4 IDs at 10 Hz in stock order, 20 ms apart */
    CHECK(can_n >= 40 && can_out[0].t == 0 && can_out[0].id == 0x290);
    CHECK(hexeq(can_out[0].d, 8, "C020204D617A6461"));    /* "  Mazda" */
    CHECK(hexeq(can_out[1].d, 8, "8720362020202020")); /* " 6   " + 2 pad */
    int order_ok = 1;
    static const uint16_t ids[4] = {0x290, 0x291, 0x292, 0x28F};
    for (int i = 0; i < 40; i++) {
        if (can_out[i].id != ids[i % 4]) order_ok = 0;
        if (can_out[i].t != (uint32_t)((i / 4) * 100 + (i % 4) * 20)) order_ok = 0;
    }
    CHECK(order_ok);
    CHECK(uart_count("FC0B4000000000000000004B") == 1); /* heartbeat at 1 s */

    /* splash clears by itself after 3 s if the radio sends nothing */
    run_until(&g_app, 3100);
    { int blank = 0; for (int i = 0; i < can_n; i++) if (can_out[i].t > 3000 && can_out[i].id == 0x290 && hexeq(can_out[i].d, 8, "C020202020202020")) blank++; CHECK(blank >= 1); }

    /* radio display text */
    feed_uart(&g_app, "FD0F07526169736520546563682020");
    { /* append checksum */
        uint8_t f[16];
        raise_build(f, 0xFD, 0x07, (const uint8_t *)"Raise Tech  ", 12);
        reset_io();
        for (int i = 0; i < 16; i++) app_on_uart_byte(&g_app, f[i], now_ms);
    }
    run_until(&g_app, now_ms + 200);
    int seen = 0;
    for (int i = 0; i < can_n; i++)
        if (can_out[i].id == 0x290 && hexeq(can_out[i].d, 8, "C052616973652054")) seen++;
    CHECK(seen == 2);

    /* quick HOUR tap: release 30 ms after press -> still held for >= 2 frames */
    reset_io();
    feed_uart(&g_app, "FD050640004B");
    run_until(&g_app, now_ms + 30);
    feed_uart(&g_app, "FD050600000B");
    run_until(&g_app, now_ms + 370);
    int held = 0, idle_after = 0;
    for (int i = 0; i < can_n; i++)
        if (can_out[i].id == 0x28F) {
            if (hexeq(can_out[i].d, 8, "8000000000000010")) held++;
            else if (held) idle_after++;
        }
    CHECK(held == 2 && idle_after >= 1);

    /* steering MODE press -> FC 04 12 11 27, release -> FC 04 12 00 16 */
    reset_io();
    for (int i = 0; i < 20; i++) { now_ms += 5; app_on_swc_adc(&g_app, 2094, now_ms); app_tick(&g_app, now_ms); }
    for (int i = 0; i < 20; i++) { now_ms += 5; app_on_swc_adc(&g_app, 3423, now_ms); app_tick(&g_app, now_ms); }
    CHECK(uart_count("FC04121127") == 1 && uart_count("FC04120016") == 1);

    /* engine data -> report every 1 s while fresh; TPMS polls start once the cluster is alive */
    reset_io();
    const uint8_t f423[8] = {0x00, 0x00, 0x0C, 0xE4, 0x7B, 0, 0, 0};
    const uint8_t f39e[8] = {0x02, 0x00, 0x82, 0, 0, 0, 0, 0};
    uint32_t end = now_ms + 4000;
    while (now_ms < end) {
        now_ms++;
        if (now_ms % 110 == 0) app_on_can(&g_app, 0x423, f423, 8, now_ms);
        if (now_ms % 100 == 0) app_on_can(&g_app, 0x39E, f39e, 8, now_ms);
        app_tick(&g_app, now_ms);
    }
    uint8_t p[5] = {0x0C, 0xE4, 0x7B, 0x00, 0x03}, rpt[10];
    report_build(rpt, RPT_ENGINE, p);
    char hex[21];
    for (int i = 0; i < 10; i++) sprintf(hex + 2 * i, "%02X", rpt[i]);
    int er = uart_count(hex);
    CHECK(er >= 3 && er <= 4);
    int req = 0;
    for (int i = 0; i < can_n; i++) req += can_out[i].id == 0x720;
    CHECK(req >= 1);
    CHECK(rpt[0] == 0xFC && rpt[1] == 0x09 && rpt[2] == 0x31);

    /* mailboxes full: skipped, not queued; schedule continues */
    can_busy = 1;
    uint32_t skipped = g_app.can_tx_skipped;
    run_until(&g_app, now_ms + 200);
    can_busy = 0;
    CHECK(g_app.can_tx_skipped >= skipped + 8);
}

static void feed_frame(app_t *a, uint8_t cmd, const uint8_t *d, uint8_t n)
{
    uint8_t f[RAISE_MAX_FRAME];
    uint8_t len = raise_build(f, RAISE_HDR_FD, cmd, d, n);
    for (uint8_t i = 0; i < len; i++) app_on_uart_byte(a, f[i], now_ms);
}

/* hold one ladder level for ms, sampling every 5 ms like main.c */
static void hold_adc(app_t *a, uint16_t count, uint32_t ms)
{
    uint32_t end = now_ms + ms;
    while (now_ms < end) {
        run_until(a, now_ms + 5);
        app_on_swc_adc(a, count, now_ms);
    }
}

/* v0.9: the box draws "VOL ▲/▼" itself on the wheel key; off by command 04 (stored), status flag 0x40 */
static void test_v09(void)
{
    const app_config_t cfg = {.tpms_enabled = 0, .volume_repeat = 1};
    now_ms = 300000;
    app_init(&g_app, &cfg, now_ms);
    hold_adc(&g_app, 3420, 3500);
    feed_frame(&g_app, 0x07, (const uint8_t *)"Song title  ", 12);
    hold_adc(&g_app, 3420, 300);
    reset_io();
    uint32_t t0 = now_ms;
    hold_adc(&g_app, 532, 200);                 /* Vol+ */
    const char up[12] = {' ', ' ', ' ', 'V', 'O', 'L', ' ', 0x1E, ' ', ' ', ' ', ' '};
    uint8_t l[8], r[8];
    mz_build_disp(up, l, r);
    int first = -1;
    for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x290 && memcmp(can_out[i].d, l, 8) == 0) { first = i; break; }
    CHECK(first >= 0 && can_out[first].t - t0 <= 80);   /* debounce + next burst */
    CHECK(uart_count("FC0412142A") >= 1);              /* the radio still gets the key (it changes the volume) */
    hold_adc(&g_app, 3420, 2300);                       /* released: arrow gone after 2 s, song back */
    CHECK(g_app.ovl_until == 0);
    /* status flag 0x40 on by default */
    CHECK((g_app.set.vol_arrows_off == 0));
    /* turn off: no overlay on Vol+ */
    uint8_t off[2] = {0x04, 0};
    feed_frame(&g_app, 0x31, off, 2);
    CHECK(g_app.set.vol_arrows_off == 1);
    hold_adc(&g_app, 532, 200);
    CHECK(g_app.ovl_until == 0);
    hold_adc(&g_app, 3420, 200);
    uint8_t on[2] = {0x04, 1};
    feed_frame(&g_app, 0x31, on, 2);
    CHECK(g_app.set.vol_arrows_off == 0);

    /* v0.10: MODE tap = key on release; MODE hold = report 05 02, no key */
    reset_io();
    hold_adc(&g_app, 2094, 200);
    CHECK(uart_count("FC04121127") == 0);               /* undecided while down */
    hold_adc(&g_app, 3420, 100);
    CHECK(uart_count("FC04121127") == 1 && uart_count("FC04120016") == 1);
    reset_io();
    hold_adc(&g_app, 2094, 1200);
    hold_adc(&g_app, 3420, 100);
    CHECK(uart_count("FC04121127") == 0 && uart_count("FC0931050200000000") == 1);

    /* v0.11: bit override on 0x292 byte 3 bit 0, then cleared */
    uint8_t o[5] = {0x05, 2, 3, 0x01, 0x01};
    feed_frame(&g_app, 0x31, o, 5);
    reset_io();
    hold_adc(&g_app, 3420, 250);
    { int ok = 0; for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x292) ok = hexeq(can_out[i].d, 8, "0000000120000000"); CHECK(ok); }
    uint8_t clr[1] = {0x05};
    feed_frame(&g_app, 0x31, clr, 1);
    reset_io();
    hold_adc(&g_app, 3420, 250);
    { int ok = 0; for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x292) ok = hexeq(can_out[i].d, 8, "0000000020000000"); CHECK(ok); }
}

static void test_v04(void)
{
    const app_config_t cfg = {.tpms_enabled = 0, .volume_repeat = 1};
    now_ms = 100000;
    app_init(&g_app, &cfg, now_ms);
    hold_adc(&g_app, 3420, 3500); /* idle, splash gone */
    reset_io();

    /* overlay: shows over the radio text, which keeps updating underneath, then comes back */
    feed_frame(&g_app, 0x07, (const uint8_t *)"Turn left   ", 12);
    uint8_t ov[14] = {0x01, 20};
    memcpy(ov + 2, "Volume 15   ", 12);
    feed_frame(&g_app, 0x31, ov, 14);
    run_until(&g_app, now_ms + 300);
    uint8_t l[8], r[8];
    mz_build_disp("Volume 15   ", l, r);
    { int ok = 0; for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x290 && can_out[i].t > now_ms - 150) ok = memcmp(can_out[i].d, l, 8) == 0; CHECK(ok); }
    feed_frame(&g_app, 0x07, (const uint8_t *)"Turn right  ", 12);
    run_until(&g_app, now_ms + 1800); /* 2 s overlay over (v0.8 bursts at once on a change: look after it) */
    reset_io();
    run_until(&g_app, now_ms + 200);
    mz_build_disp("Turn right  ", l, r);
    int base = 0, vol = 0;
    uint8_t vl[8], vr[8];
    mz_build_disp("Volume 15   ", vl, vr);
    for (int i = 0; i < can_n; i++) {
        if (can_out[i].id == 0x290 && memcmp(can_out[i].d, l, 8) == 0) base++;
        if (can_out[i].id == 0x290 && memcmp(can_out[i].d, vl, 8) == 0) vol++;
    }
    CHECK(base >= 1 && vol == 0);
    /* v0.8: a text change goes out at once (not up to 100 ms later), and 0x290/0x291 of one burst carry the same text */
    run_until(&g_app, now_ms + 70);           /* somewhere between bursts */
    reset_io();
    uint32_t t_change = now_ms;
    feed_frame(&g_app, 0x07, (const uint8_t *)"ABCDEFGHIJKL", 12);
    run_until(&g_app, now_ms + 300);
    {
        uint8_t nl[8], nr[8];
        mz_build_disp("ABCDEFGHIJKL", nl, nr);
        int first = -1;
        for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x290 && memcmp(can_out[i].d, nl, 8) == 0) { first = i; break; }
        if (first >= 0) printf("  first new 0x290 %u ms after the change\n", (unsigned)(can_out[first].t - t_change));
        CHECK(first >= 0 && can_out[first].t - t_change <= 45);   /* was up to 100 ms */
        int pair_ok = 1;   /* every new-text 0x291 follows a new-text 0x290 */
        for (int i = 0; i < can_n; i++) if (can_out[i].id == 0x291 && memcmp(can_out[i].d, nr, 8) == 0) {
            int j = i - 1; while (j >= 0 && can_out[j].id != 0x290) j--;
            if (j < 0 || memcmp(can_out[j].d, nl, 8) != 0) pair_ok = 0;
        }
        CHECK(pair_ok);
    }
    /* DUR 0 removes an overlay at once */
    feed_frame(&g_app, 0x31, ov, 14);
    uint8_t off[2] = {0x01, 0};
    feed_frame(&g_app, 0x31, off, 2);
    CHECK(g_app.ovl_until == 0);

    /* Mute tap: mute + release on letting go, no "held" report */
    reset_io();
    hold_adc(&g_app, 2772, 300);
    CHECK(uart_count("FC041216") == 0); /* nothing yet while down */
    hold_adc(&g_app, 3420, 100);
    CHECK(uart_count("FC0412162C") == 1 && uart_count("FC04120016") == 1);
    CHECK(uart_count("FC093105") == 0);
    /* Mute hold: the held report once, never a mute */
    reset_io();
    hold_adc(&g_app, 2772, 2000);
    hold_adc(&g_app, 3420, 100);
    CHECK(uart_count("FC09310501") == 1);
    CHECK(uart_count("FC0412162C") == 0);

    /* repeat timing from the radio: 30 ms units -> delay 300, period 100 */
    uint8_t rt[4] = {0x02, 30, 10, 10};
    feed_frame(&g_app, 0x31, rt, 4);
    CHECK(g_app.swc.rep_delay == 300 && g_app.swc.rep_period == 100);
    reset_io();
    hold_adc(&g_app, 532, 1000); /* Vol+ ~0.43 V */
    int ups = uart_count("FC0412142A");
    CHECK(ups >= 7 && ups <= 9); /* 1 press + repeats at ~315..985 ms */
    uint8_t rt0[4] = {0x02, 0, 0, 0};
    feed_frame(&g_app, 0x31, rt0, 4);
    CHECK(g_app.swc.repeat_enable == 0);

    /* welcome setting: stored, used from the next power-on */
    CHECK(g_app.set.splash_on == 1 && memcmp(g_app.set.splash, "  Mazda 6   ", 12) == 0); /* erased flash -> defaults */
    settings_writes = 0;
    uint8_t w_off[2] = {0x03, 0};
    feed_frame(&g_app, 0x31, w_off, 2);
    CHECK(settings_writes == 1);
    feed_frame(&g_app, 0x31, w_off, 2); /* same again: no flash write */
    CHECK(settings_writes == 1);
    app_init(&g_app, &cfg, now_ms); /* power cycle */
    CHECK(g_app.splash_until == 0 && memcmp(g_app.text, "            ", 12) == 0);
    uint8_t w_txt[14] = {0x03, 1};
    memcpy(w_txt + 2, "   Hello    ", 12);
    feed_frame(&g_app, 0x31, w_txt, 14);
    app_init(&g_app, &cfg, now_ms);
    CHECK(g_app.splash_until != 0 && memcmp(g_app.text, "   Hello    ", 12) == 0);
    settings_store[5] ^= 0x55; /* corrupted -> defaults */
    app_init(&g_app, &cfg, now_ms);
    CHECK(g_app.set.splash_on == 1 && memcmp(g_app.text, "  Mazda 6   ", 12) == 0);
    memset(settings_store, 0xFF, sizeof settings_store); /* back to erased for the other tests */
}

static void test_v06(void)
{
    const uint8_t boot[5] = {0x0F, 'B', 'O', 'O', 'T'}, bad[5] = {0x0F, 'B', 'O', 'O', 'X'};
    app_config_t cfg = {.tpms_enabled = 0, .volume_repeat = 1, .has_bootloader = 0};
    now_ms = 200000;
    app_init(&g_app, &cfg, now_ms);
    boot_requests = 0;
    feed_frame(&g_app, 0x31, boot, 5); /* no bootloader under us (old SWD layout): ignore */
    CHECK(boot_requests == 0);
    cfg.has_bootloader = 1;
    app_init(&g_app, &cfg, now_ms);
    feed_frame(&g_app, 0x31, bad, 5);
    CHECK(boot_requests == 0);
    feed_frame(&g_app, 0x31, boot, 5);
    CHECK(boot_requests == 1);
    /* the FD 08 frame fits the parser; status reports fw 0.6 + flag 0x20 */
    reset_io();
    run_until(&g_app, now_ms + APP_STATUS_RPT_MS + 10);
    int ok = 0;
    for (int i = 0; i + 10 <= uart_n; i++)
        if (uart_out[i] == 0xFC && uart_out[i + 1] == 0x09 && uart_out[i + 3] == 0x04)
            ok = uart_out[i + 4] == FW_MAJOR && uart_out[i + 5] == FW_MINOR && (uart_out[i + 6] & 0x20);
    CHECK(ok);
}

int main(void)
{
    memset(settings_store, 0xFF, sizeof settings_store); /* erased flash */
    test_v04();
    test_v09();
    test_raise();
    test_frames();
    test_swc_windows();
    test_swc_debounce();
    test_tpms();
    test_app();
    test_v06();
    printf("%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
