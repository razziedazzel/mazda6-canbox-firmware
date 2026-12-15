#include "app.h"

#include <stddef.h>
#include <string.h>

#include "hal.h"
#include "report.h"

app_t g_app;

/* A clock-button press is held on 0x28F for at least this many frames, even if the radio's
 * release (FD 05 06 00 00) arrives sooner, so a quick tap is never lost between bursts. */
#define BTN_MIN_FRAMES 2


static int fresh(uint32_t now, uint32_t at) { return (uint32_t)(now - at) < APP_FRESH_MS; }

static uint32_t settings_check(const app_settings_t *s)
{
    const uint8_t *b = (const uint8_t *)s;
    uint32_t c = s->magic;
    for (unsigned i = 0; i < offsetof(app_settings_t, check); i++) c ^= (uint32_t)b[i] << ((i & 3) * 8);
    return c;
}

static void settings_defaults(app_settings_t *s)
{
    memset(s, 0, sizeof(*s));
    s->magic = APP_SETTINGS_MAGIC;
    s->splash_on = 1;
    memcpy(s->splash, APP_SPLASH, MZ_TEXT_LEN);
}

void app_init(app_t *a, const app_config_t *cfg, uint32_t now)
{
    memset(a, 0, sizeof(*a));
    a->cfg = *cfg;
    hal_settings_load(&a->set, sizeof a->set);
    if (a->set.magic != APP_SETTINGS_MAGIC || a->set.check != settings_check(&a->set)) settings_defaults(&a->set);
    if (a->set.splash_on) {
        mz_set_text(a->text, (const uint8_t *)a->set.splash, MZ_TEXT_LEN);
        a->splash_until = now + APP_SPLASH_MS;
        if (!a->splash_until) a->splash_until = 1;
    } else {
        memset(a->text, ' ', MZ_TEXT_LEN);
    }
    raise_rx_init(&a->rx);
    swc_init(&a->swc, cfg->volume_repeat);
    tpms_init(&a->tpms, cfg->tpms_enabled, now);
    a->reverse = -1;
    a->next_burst = now;   /* first CAN frame right away (stock waited ~1 s) */
    a->next_hb = now + 1000;
    a->next_eng_rpt = now + APP_ENGINE_RPT_MS;
    a->next_status = now + 2000;
}

static void send_key(uint8_t code)
{
    uint8_t f[8];
    uint8_t n = raise_build(f, RAISE_HDR_FC, 0x12, &code, 1);
    hal_uart_send(f, n);
}

static void send_report(uint8_t type, const uint8_t p[5])
{
    uint8_t f[12];
    uint8_t n = report_build(f, type, p);
    hal_uart_send(f, n);
}

static void can_send(app_t *a, uint16_t id, const uint8_t d[8])
{
    if (hal_can_send(id, d, 8))
        a->can_tx++;
    else
        a->can_tx_skipped++;
}

static const char *shown(const app_t *a) { return a->ovl_until ? a->ovl : a->text; }

static void ovr(const app_t *a, uint8_t f, uint8_t d[8])
{
    for (int b = 0; b < 8; b++) d[b] = (uint8_t)((d[b] & ~a->ovr_mask[f][b]) | (a->ovr_val[f][b] & a->ovr_mask[f][b]));
}

static void burst_slot(app_t *a, uint8_t slot, uint32_t now)
{
    uint8_t l[8], r[8], d[8];
    switch (slot) {
    case 0:
        memcpy(a->snap, shown(a), MZ_TEXT_LEN); /* both halves from one text (v0.8: no half-old/half-new frame) */
        mz_build_disp(a->snap, l, r);
        ovr(a, 0, l);
        can_send(a, MZ_ID_DISP_L, l);
        break;
    case 1:
        mz_build_disp(a->snap, l, r);
        ovr(a, 1, r);
        can_send(a, MZ_ID_DISP_R, r);
        break;
    case 2:
        mz_build_292(d);
        ovr(a, 2, d);
        can_send(a, MZ_ID_STATUS_292, d);
        break;
    default:
        if (a->btn_bits && (uint32_t)(now - a->btn_at) > APP_BTN_HOLD_MAX_MS) a->btn_bits = 0;
        mz_build_buttons(a->btn_bits, d);
        ovr(a, 3, d);
        can_send(a, MZ_ID_BUTTONS, d);
        if (a->btn_bits) {
            if (a->btn_frames < 255) a->btn_frames++;
            if (a->btn_pending_release && a->btn_frames >= BTN_MIN_FRAMES) {
                a->btn_bits = 0;
                a->btn_pending_release = 0;
            }
        }
        break;
    }
}

static void handle_frame(app_t *a, const uint8_t *f, uint8_t n, uint32_t now)
{
    a->uart_frames++;
    if (f[0] != RAISE_HDR_FD || n < 4) return; /* the radio only sends FD commands */
    uint8_t cmd = f[2];
    const uint8_t *d = f + 3;
    uint8_t dn = (uint8_t)(n - 4);

    switch (cmd) {
    case 0x07: /* display text, 12 chars */
        mz_set_text(a->text, d, dn);
        a->splash_until = 0; /* the radio owns the display now */
        break;
    case 0x06: /* clock buttons held: KK 00 */
        if (dn >= 1) {
            uint8_t bits = d[0] & (MZ_BTN_CLOCK | MZ_BTN_HOUR | MZ_BTN_MINUTE);
            if (bits) {
                a->btn_bits = bits;
                a->btn_at = now;
                a->btn_frames = 0;
                a->btn_pending_release = 0;
            } else if (a->btn_bits) {
                if (a->btn_frames >= BTN_MIN_FRAMES)
                    a->btn_bits = 0;
                else
                    a->btn_pending_release = 1;
            }
        }
        break;
    case 0x31: /* our own commands */
        if (dn >= 2 && d[0] == 0x01) { /* overlay text */
            if (d[1] == 0) {
                a->ovl_until = 0;
            } else {
                mz_set_text(a->ovl, d + 2, (uint8_t)(dn - 2));
                a->ovl_until = now + (uint32_t)d[1] * 100u;
                if (!a->ovl_until) a->ovl_until = 1;
            }
        } else if (dn >= 4 && d[0] == 0x02) { /* volume repeat timing, 10 ms units */
            a->swc.repeat_enable = d[1] != 0;
            if (d[1]) {
                a->swc.rep_delay = (uint16_t)(d[1] * 10u);
                a->swc.rep_period = (uint16_t)((d[2] ? d[2] : 15u) * 10u);
                a->swc.rep_fast = (uint16_t)((d[3] ? d[3] : d[2] ? d[2] : 10u) * 10u);
            }
        } else if (dn >= 2 && d[0] == 0x03) { /* welcome on/off (+ optional new text), stored */
            app_settings_t n = a->set;
            n.splash_on = d[1] ? 1 : 0;
            if (dn >= 2 + MZ_TEXT_LEN) mz_set_text(n.splash, d + 2, MZ_TEXT_LEN);
            n.check = settings_check(&n);
            if (memcmp(&n, &a->set, sizeof n) != 0) {
                a->set = n;
                hal_settings_save(&a->set, sizeof a->set);
                a->settings_saves++;
            }
        } else if (d[0] == 0x05) { /* bit override (icon scan) */
            if (dn >= 5 && d[1] < 4 && d[2] < 8) {
                a->ovr_val[d[1]][d[2]] = d[3];
                a->ovr_mask[d[1]][d[2]] = d[4];
            } else if (dn == 1) {
                memset(a->ovr_mask, 0, sizeof a->ovr_mask);
            }
        } else if (dn >= 2 && d[0] == 0x04) { /* box-drawn volume arrows on/off, stored */
            app_settings_t n = a->set;
            n.vol_arrows_off = d[1] ? 0 : 1;
            n.check = settings_check(&n);
            if (memcmp(&n, &a->set, sizeof n) != 0) {
                a->set = n;
                hal_settings_save(&a->set, sizeof a->set);
                a->settings_saves++;
            }
        } else if (dn >= 5 && d[0] == 0x0F && !memcmp(d + 1, "BOOT", 4)) { /* update over the UART */
            if (a->cfg.has_bootloader) hal_enter_bootloader();
        } else {
            a->unknown_cmds++;
        }
        break;
    case 0x85: /* time push HH MM (the car ignores it; kept for status only) */
        if (dn >= 2) {
            a->radio_hh = d[0];
            a->radio_mm = d[1];
        }
        break;
    default:
        a->unknown_cmds++;
        break;
    }
}

void app_on_uart_byte(app_t *a, uint8_t b, uint32_t now)
{
    uint8_t n = raise_rx_byte(&a->rx, b, a->frame);
    if (n) handle_frame(a, a->frame, n, now);
}

void app_on_can(app_t *a, uint16_t id, const uint8_t *d, uint8_t len, uint32_t now)
{
    a->can_rx++;
    switch (id) {
    case MZ_ID_ENGINE:
        if (mz_parse_engine(d, len, &a->eng)) {
            a->eng_at = now;
            a->have_eng = 1;
        }
        break;
    case MZ_ID_BODY: {
        int r = mz_parse_reverse(d, len);
        if (r >= 0) {
            a->reverse = (int8_t)r;
            a->rev_at = now;
        }
        break;
    }
    case TPMS_RESP_ID:
        tpms_on_reply(&a->tpms, d, len, now);
        break;
    case TPMS_REQ_ID: /* we never receive our own frames, so this is another tester */
        tpms_on_foreign_request(&a->tpms, now);
        break;
    default:
        break;
    }
}

void app_on_swc_adc(app_t *a, uint16_t count, uint32_t now)
{
    swc_event_t ev[2];
    a->last_adc = count;
    uint8_t n = swc_sample(&a->swc, count, now, ev);
    for (uint8_t i = 0; i < n; i++) {
        if (ev[i].key == SWC_MUTE) { /* tap vs hold is decided on release / in app_tick */
            if (ev[i].type == SWC_EV_PRESS) {
                a->mute_state = 1;
                a->mute_at = now;
            } else {
                if (a->mute_state == 1) {
                    send_key(swc_code(SWC_MUTE));
                    send_key(0x00);
                }
                a->mute_state = 0;
            }
            continue;
        }
        if (ev[i].key == SWC_MODE) { /* v0.10: tap (sent on release) vs hold (report), like Mute */
            if (ev[i].type == SWC_EV_PRESS) {
                a->mode_state = 1;
                a->mode_at = now;
            } else {
                if (a->mode_state == 1) {
                    send_key(swc_code(SWC_MODE));
                    send_key(0x00);
                }
                a->mode_state = 0;
            }
            continue;
        }
        send_key(ev[i].type == SWC_EV_PRESS ? swc_code(ev[i].key) : 0x00);
        if (ev[i].type == SWC_EV_PRESS && (ev[i].key == SWC_VOL_UP || ev[i].key == SWC_VOL_DN) && !a->set.vol_arrows_off) {
            /* v0.9: draw it here, ~1 ms to the next CAN burst, no round trip through the radio */
            static const char up[MZ_TEXT_LEN] = {' ', ' ', ' ', 'V', 'O', 'L', ' ', 0x1E, ' ', ' ', ' ', ' '};
            static const char dn[MZ_TEXT_LEN] = {' ', ' ', ' ', 'V', 'O', 'L', ' ', 0x1F, ' ', ' ', ' ', ' '};
            memcpy(a->ovl, ev[i].key == SWC_VOL_UP ? up : dn, MZ_TEXT_LEN);
            a->ovl_until = now + APP_VOL_ARROW_MS;
            if (!a->ovl_until) a->ovl_until = 1;
        }
    }
}

static int due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

void app_tick(app_t *a, uint32_t now)
{
    if (a->ovl_until && due(now, a->ovl_until)) a->ovl_until = 0;
    if (a->mute_state == 1 && (uint32_t)(now - a->mute_at) >= APP_MUTE_HOLD_MS) {
        const uint8_t p[5] = {0x01, 0, 0, 0, 0};
        send_report(RPT_KEY, p);
        a->mute_state = 2;
    }
    if (a->mode_state == 1 && (uint32_t)(now - a->mode_at) >= APP_MODE_HOLD_MS) {
        const uint8_t p[5] = {0x02, 0, 0, 0, 0};
        send_report(RPT_KEY, p);
        a->mode_state = 2;
    }
    if (a->splash_until && due(now, a->splash_until)) {
        memset(a->text, ' ', MZ_TEXT_LEN);
        a->splash_until = 0;
    }

    /* CAN burst: 290 / 291 / 292 / 28F, 20 ms apart, every 100 ms */
    if ((int32_t)(now - a->next_burst) > 5 * APP_CYCLE_MS) { /* stalled (debugger): resync */
        a->next_burst = now;
        a->slot = 0;
    }
    /* v0.8: new text -> start the next burst now instead of up to 100 ms later (only between bursts, so the
     * display never sees a burst cut short; at most one extra burst per change). */
    if (memcmp(shown(a), a->snap, MZ_TEXT_LEN) != 0) {
        if (a->slot == 0 && !due(now, a->next_burst)) {
            a->next_burst = now;           /* between bursts */
        } else if (a->slot == 1) {
            a->next_burst = now;           /* old 0x290 out, old 0x291 not yet: restart with the new text */
            a->slot = 0;
        }                                  /* slot 2/3: 0x292/0x28F finish first (<= 40 ms), then the next burst */
    }
    while (due(now, a->next_burst + (uint32_t)a->slot * APP_SLOT_MS)) {
        burst_slot(a, a->slot, now);
        if (++a->slot >= 4) {
            a->slot = 0;
            a->next_burst += APP_CYCLE_MS;
        }
    }

    if (due(now, a->next_hb)) {
        static const uint8_t z[8] = {0};
        uint8_t f[12];
        uint8_t n = raise_build(f, RAISE_HDR_FC, 0x40, z, 8);
        hal_uart_send(f, n);
        a->next_hb = now + APP_HEARTBEAT_MS;
    }

    int eng_ok = a->have_eng && fresh(now, a->eng_at);
    if (due(now, a->next_eng_rpt)) {
        a->next_eng_rpt = now + APP_ENGINE_RPT_MS;
        if (eng_ok) {
            int rev_ok = a->reverse >= 0 && fresh(now, a->rev_at);
            uint8_t p[5] = {(uint8_t)(a->eng.rpm_raw >> 8), (uint8_t)a->eng.rpm_raw, a->eng.coolant,
                            a->eng.speed_raw,
                            (uint8_t)((rev_ok && a->reverse ? 0x01 : 0) | (rev_ok ? 0x02 : 0))};
            send_report(RPT_ENGINE, p);
        }
    }

    uint8_t req[8];
    if (tpms_poll(&a->tpms, now, eng_ok, req)) can_send(a, TPMS_REQ_ID, req);
    if (a->tpms.sweep_done) {
        a->tpms.sweep_done = 0;
        uint8_t fr = a->tpms.fresh;
        uint8_t p[5], t[5];
        for (int i = 0; i < TPMS_SLOTS; i++) {
            p[i] = a->tpms.pressure_raw[i];
            t[i] = a->tpms.temp_raw[i];
        }
        p[4] = fr & 0x0F;
        t[4] = (uint8_t)(fr >> 4);
        if (fr) {
            send_report(RPT_TPMS_P, p);
            send_report(RPT_TPMS_T, t);
        }
    }

    if (due(now, a->next_status)) {
        a->next_status = now + APP_STATUS_RPT_MS;
        uint8_t flags = (uint8_t)((a->can_rx ? 0x01 : 0) | (eng_ok ? 0x02 : 0) |
                                  (a->tpms.enabled ? 0x04 : 0) | (a->swc.faults ? 0x08 : 0) | (a->set.splash_on ? 0x10 : 0) |
                                  (a->cfg.has_bootloader ? 0x20 : 0) | (a->set.vol_arrows_off ? 0 : 0x40));
        uint8_t p[5] = {FW_MAJOR, FW_MINOR, flags, (uint8_t)(a->last_adc >> 8), (uint8_t)a->last_adc};
        send_report(RPT_STATUS, p);
    }
}
