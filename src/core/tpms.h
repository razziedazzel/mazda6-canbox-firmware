/*
 * Tire pressures + temperatures from the instrument cluster (the TPMS receiver) on can1.
 * Same reads the author's phone app already used in the car:
 *
 *   request  0x720  03 22 2A xx 00 00 00 00      (UDS ReadDataByIdentifier, single frame)
 *   reply    0x728  04 62 2A xx RAW ...          (single frame)
 *   pressure DIDs 0x2A05..0x2A08 = wheel-unit slot 1..4, psi  = RAW / 5
 *   temp     DIDs 0x2A0A..0x2A0D = slot 1..4,            degC = RAW - 50
 *   RAW 0 = sensor asleep (car parked a while) -> "unknown", not 0 psi.
 *   Slot -> wheel position changes when tires are rotated, so the box reports SLOTS and the
 *   radio maps them (today: 1 LF, 2 LR, 3 RR, 4 RF).
 *
 * Safety rules (owner, memory radio-can-diag-reads): read-only, these 8 DIDs only, never a
 * session change / clear / write. We also stay quiet when another tester is on 0x720
 * (FORScan, the Pi), and only poll while the cluster is alive (0x423 seen recently).
 */
#ifndef TPMS_H
#define TPMS_H

#include <stdint.h>

#define TPMS_REQ_ID 0x720
#define TPMS_RESP_ID 0x728
#define TPMS_SLOTS 4

#define TPMS_STEP_MS 250        /* time between two requests inside a sweep */
#define TPMS_REPLY_TIMEOUT_MS 200
#define TPMS_SWEEP_PERIOD_MS 10000 /* start a sweep every 10 s (8 requests ~2 s) */
#define TPMS_FOREIGN_BACKOFF_MS 30000

typedef struct {
    uint8_t enabled;
    uint8_t pressure_raw[TPMS_SLOTS]; /* last good raw value, 0 = unknown/asleep */
    uint8_t temp_raw[TPMS_SLOTS];
    uint8_t fresh;          /* bit per DID index 0..7: value refreshed in the current sweep */
    uint8_t sweep_done;     /* set when a sweep ends; caller sends the report and clears it */

    /* internals */
    uint8_t idx;            /* next DID index 0..7 (0-3 pressure, 4-7 temperature) */
    uint8_t waiting;        /* a request is outstanding */
    uint8_t in_sweep;
    uint32_t sent_at;
    uint32_t next_at;
    uint32_t quiet_until;   /* foreign tester seen: stay off the bus until then */

    /* statistics (SWD-readable) */
    uint32_t requests, replies, negatives, timeouts, foreign;
} tpms_t;

void tpms_init(tpms_t *t, uint8_t enabled, uint32_t now);

/* Call often. If a request should be sent now, fills data[8] and returns 1. cluster_alive = the
 * cluster's 0x423 has been seen within the last second (so the bus is up and the car is on). */
int tpms_poll(tpms_t *t, uint32_t now, int cluster_alive, uint8_t data[8]);

/* Feed a received frame with ID 0x728. */
void tpms_on_reply(tpms_t *t, const uint8_t *d, uint8_t len, uint32_t now);

/* Feed a received frame with ID 0x720: someone else is talking to the cluster. */
void tpms_on_foreign_request(tpms_t *t, uint32_t now);

uint16_t tpms_did(uint8_t idx); /* 0..7 -> DID */

#endif
