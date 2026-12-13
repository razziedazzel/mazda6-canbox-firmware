#include "swc.h"

#include <string.h>

/* Window boundaries (12-bit counts) = geometric midpoints between neighbouring ladder
 * resistances, converted with the measured 991 ohm pull-up (PORT-NOTES.md). Below
 * SWC_MIN_VALID is treated as a fault (short to ground) rather than Vol-, so a harness
 * short can never hold volume-down. Above SWC_MAX_VALID (ladder disconnected, green
 * floating at the pull-up) counts as released. */
#define SWC_MIN_VALID 100u
#define B_VOLDN_VOLUP 336u
#define B_VOLUP_SKUP 716u
#define B_SKUP_SKDN 1200u
#define B_SKDN_MODE 1781u
#define B_MODE_MUTE 2435u
#define B_MUTE_OPEN 3128u

uint8_t swc_code(swc_key_t k)
{
    switch (k) {
    case SWC_VOL_DN: return 0x15;
    case SWC_VOL_UP: return 0x14;
    case SWC_SEEK_UP: return 0x13;
    case SWC_SEEK_DN: return 0x12;
    case SWC_MODE: return 0x11;
    case SWC_MUTE: return 0x16;
    default: return 0x00;
    }
}

swc_key_t swc_classify(uint16_t c)
{
    if (c < SWC_MIN_VALID) return SWC_FAULT;
    if (c < B_VOLDN_VOLUP) return SWC_VOL_DN;
    if (c < B_VOLUP_SKUP) return SWC_VOL_UP;
    if (c < B_SKUP_SKDN) return SWC_SEEK_UP;
    if (c < B_SKDN_MODE) return SWC_SEEK_DN;
    if (c < B_MODE_MUTE) return SWC_MODE;
    if (c < B_MUTE_OPEN) return SWC_MUTE;
    return SWC_NONE;
}

void swc_init(swc_t *s, uint8_t repeat_enable)
{
    memset(s, 0, sizeof(*s));
    s->repeat_enable = repeat_enable;
    s->rep_delay = SWC_REPEAT_DELAY_MS;
    s->rep_period = SWC_REPEAT_PERIOD_MS;
    s->rep_fast = SWC_REPEAT_FAST_MS;
    s->rep_fast_after = SWC_REPEAT_FAST_AFTER_MS;
}

static int is_volume(swc_key_t k) { return k == SWC_VOL_UP || k == SWC_VOL_DN; }

uint8_t swc_sample(swc_t *s, uint16_t count, uint32_t now, swc_event_t ev[2])
{
    uint8_t n = 0;
    swc_key_t k = swc_classify(count);
    if (k == SWC_FAULT) {
        s->faults++;
        k = SWC_NONE; /* a fault releases whatever was held */
    }

    /* Only count a sample toward confirmation if the voltage has settled: while the input
     * swings between levels (RC filter on the board) it crosses other buttons' windows. */
    uint16_t d = count > s->last_count ? (uint16_t)(count - s->last_count) : (uint16_t)(s->last_count - count);
    s->last_count = count;
    if (k == s->cand && d <= SWC_SETTLE_DELTA) {
        if (s->cand_n < 255) s->cand_n++;
    } else {
        s->cand = k;
        s->cand_n = 1;
    }

    if (s->cand_n >= SWC_CONFIRM_SAMPLES && s->cand != s->stable) {
        if (s->stable != SWC_NONE) {
            ev[n].type = SWC_EV_RELEASE;
            ev[n].key = s->stable;
            n++;
        }
        s->stable = s->cand;
        if (s->stable != SWC_NONE) {
            ev[n].type = SWC_EV_PRESS;
            ev[n].key = s->stable;
            n++;
            s->presses++;
            s->pressed_at = now;
            s->next_repeat = now + s->rep_delay;
        }
        return n;
    }

    if (s->repeat_enable && is_volume(s->stable) && (int32_t)(now - s->next_repeat) >= 0) {
        ev[0].type = SWC_EV_RELEASE;
        ev[0].key = s->stable;
        ev[1].type = SWC_EV_PRESS;
        ev[1].key = s->stable;
        s->next_repeat = now + ((uint32_t)(now - s->pressed_at) >= s->rep_fast_after ? s->rep_fast : s->rep_period);
        return 2;
    }
    return 0;
}
