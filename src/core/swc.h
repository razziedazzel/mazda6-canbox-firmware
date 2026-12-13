/*
 * Steering-wheel audio buttons: one resistor ladder on the box's GREEN wire (factory pin 1N),
 * other end grounded (1P). The box pulls green up to its 3.3 V rail through ~991 ohm, and the
 * ADC uses the same rail, so readings are ratiometric (battery voltage does not matter).
 *
 * Measured in the car 2026-12-13 (PORT-NOTES.md "Steering-wheel ladder"):
 *   key        ohm    12-bit count   code sent to the radio (FC 04 12 <code>)
 *   Vol-        55      ~210          0x15
 *   Vol+       148      ~528          0x14
 *   Seek up    302      ~953          0x13
 *   Seek down  563     ~1481          0x12
 *   MODE      1038     ~2094          0x11  (stock box never sent it; radio maps it to MEDIA_SOURCE)
 *   Mute      2036     ~2755          0x16
 *   released  5055     ~3423          0x00 (release frame)
 */
#ifndef SWC_H
#define SWC_H

#include <stdint.h>

typedef enum {
    SWC_NONE = 0, /* released / no button */
    SWC_VOL_DN,
    SWC_VOL_UP,
    SWC_SEEK_UP,
    SWC_SEEK_DN,
    SWC_MODE,
    SWC_MUTE,
    SWC_FAULT,    /* reading outside every window (short to ground, open pull-up) */
    SWC_COUNT
} swc_key_t;

/* Radio key code for a key (FC 04 12 <code>); 0 for NONE/FAULT. */
uint8_t swc_code(swc_key_t k);

/* Classify one 12-bit sample with the measured windows. */
swc_key_t swc_classify(uint16_t count);

typedef enum { SWC_EV_NONE = 0, SWC_EV_PRESS, SWC_EV_RELEASE } swc_ev_type_t;
typedef struct { swc_ev_type_t type; swc_key_t key; } swc_event_t;

typedef struct {
    swc_key_t stable;      /* debounced key currently reported as held (NONE if released) */
    swc_key_t cand;        /* candidate class being confirmed */
    uint8_t cand_n;        /* consecutive settled samples of cand */
    uint16_t last_count;   /* previous raw sample (settling check) */
    uint32_t pressed_at;   /* ms when `stable` was pressed */
    uint32_t next_repeat;  /* ms of the next auto-repeat (volume only) */
    uint8_t repeat_enable; /* 1 = Vol+/Vol- repeat while held */
    uint16_t rep_delay, rep_period, rep_fast, rep_fast_after; /* ms */
    uint32_t presses;      /* statistics, readable over SWD */
    uint32_t faults;
} swc_t;

#define SWC_CONFIRM_SAMPLES 3     /* at 5 ms sampling = 15 ms; real taps last >= ~50 ms */
#define SWC_SETTLE_DELTA 80u      /* max change between samples to count as settled (~2 %) */
/* Volume auto-repeat defaults (all tunable at run time from the radio, see app.h FD 31 02). */
#define SWC_REPEAT_DELAY_MS 400   /* hold this long before volume starts repeating */
#define SWC_REPEAT_PERIOD_MS 150  /* then one extra step this often ... */
#define SWC_REPEAT_FAST_MS 100    /* ... and this often once held SWC_REPEAT_FAST_AFTER_MS */
#define SWC_REPEAT_FAST_AFTER_MS 1500

void swc_init(swc_t *s, uint8_t repeat_enable);

/* Feed one sample taken at time now (ms). Writes up to 2 events (release then press) into ev
 * and returns how many. Auto-repeat is emitted as RELEASE + PRESS of the same key. */
uint8_t swc_sample(swc_t *s, uint16_t count, uint32_t now, swc_event_t ev[2]);

#endif
