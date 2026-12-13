#include "tpms.h"

#include <string.h>

#define NDIDS (2 * TPMS_SLOTS)

uint16_t tpms_did(uint8_t idx)
{
    return idx < TPMS_SLOTS ? (uint16_t)(0x2A05 + idx) : (uint16_t)(0x2A0A + (idx - TPMS_SLOTS));
}

void tpms_init(tpms_t *t, uint8_t enabled, uint32_t now)
{
    memset(t, 0, sizeof(*t));
    t->enabled = enabled;
    t->next_at = now + 3000; /* let the car finish waking before the first read */
}

static int due(uint32_t now, uint32_t at) { return (int32_t)(now - at) >= 0; }

static void advance(tpms_t *t, uint32_t now)
{
    t->waiting = 0;
    t->idx++;
    if (t->idx >= NDIDS) {
        t->idx = 0;
        t->in_sweep = 0;
        t->sweep_done = 1;
        t->next_at = now + TPMS_SWEEP_PERIOD_MS - (NDIDS - 1) * TPMS_STEP_MS;
    } else {
        t->next_at = now + TPMS_STEP_MS;
    }
}

int tpms_poll(tpms_t *t, uint32_t now, int cluster_alive, uint8_t data[8])
{
    if (!t->enabled) return 0;

    if (t->waiting) {
        if (!due(now, t->sent_at + TPMS_REPLY_TIMEOUT_MS)) return 0;
        t->timeouts++;
        advance(t, now);
    }
    if (!cluster_alive || !due(now, t->quiet_until) || !due(now, t->next_at)) return 0;

    if (!t->in_sweep) {
        t->in_sweep = 1;
        t->fresh = 0;
    }
    uint16_t did = tpms_did(t->idx);
    data[0] = 0x03;
    data[1] = 0x22;
    data[2] = (uint8_t)(did >> 8);
    data[3] = (uint8_t)did;
    data[4] = data[5] = data[6] = data[7] = 0x00;
    t->waiting = 1;
    t->sent_at = now;
    t->requests++;
    return 1;
}

void tpms_on_reply(tpms_t *t, const uint8_t *d, uint8_t len, uint32_t now)
{
    if (!t->waiting || len < 4) return;
    uint8_t pci = d[0];
    if ((pci & 0xF0) != 0x00) return; /* only single frames are expected for these DIDs */
    uint8_t n = pci & 0x0F;
    uint16_t did = tpms_did(t->idx);

    if (n >= 3 && d[1] == 0x7F && d[2] == 0x22) {
        if (d[3] == 0x78) { /* response pending: wait longer */
            t->sent_at = now;
            return;
        }
        t->negatives++;
        advance(t, now);
        return;
    }
    if (n >= 4 && len >= 5 && d[1] == 0x62 && d[2] == (uint8_t)(did >> 8) && d[3] == (uint8_t)did) {
        uint8_t raw = d[4];
        if (t->idx < TPMS_SLOTS)
            t->pressure_raw[t->idx] = raw;
        else
            t->temp_raw[t->idx - TPMS_SLOTS] = raw;
        t->fresh |= (uint8_t)(1u << t->idx);
        t->replies++;
        advance(t, now);
    }
    /* anything else = a reply to someone else's request; ignore */
}

void tpms_on_foreign_request(tpms_t *t, uint32_t now)
{
    t->foreign++;
    t->quiet_until = now + TPMS_FOREIGN_BACKOFF_MS;
    if (t->waiting) { /* our pending reply may now be theirs: drop it, restart the sweep later */
        t->waiting = 0;
        t->in_sweep = 0;
        t->idx = 0;
    }
    t->next_at = t->quiet_until;
}
