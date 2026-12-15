/*
 * The box's behaviour, hardware-free. The board main loop feeds it CAN frames, UART bytes and
 * steering-ladder ADC samples, and calls app_tick() often (every 1-5 ms).
 *
 * Replaces the stock Raise RZ-MZD05 firmware (V0113) one-for-one, plus:
 *   + MODE key (0x11), + volume auto-repeat (faster the longer it is held),
 *   + Mute: a tap mutes (sent on release); a hold >= 0.8 s sends FC 09 31 05 01 instead (radio:
 *     screen off), + engine/reverse/TPMS reports (report.h),
 *   + radio -> box FD 31 commands (our own; the stock radio never sends them):
 *       FD 11 31 01 DUR t0..t11 SUM  overlay text for DUR x 100 ms over whatever the radio shows
 *                                    (volume number, MODE preview); DUR 0 = remove the overlay.
 *                                    FD 07 text keeps updating underneath and is back afterwards.
 *       FD 07 31 02 DLY PER FAST SUM volume repeat timing in 10 ms units (DLY 0 = repeat off).
 *       FD 05 31 03 ON SUM           welcome at power-on: ON 1 = on, 0 = off (blank start). Stored
 *       FD 11 31 03 01 t0..t11 SUM   in the box; also sets a new 12-char welcome text. Takes effect
 *                                    at the next power-on. Status flag 0x10 = welcome on.
 *       FD 05 31 04 ON SUM           v0.9: ON 1 = the box shows "VOL ▲" / "VOL ▼" (2 s) itself the moment Vol+/Vol-
 *                                    is pressed (and on each repeat), 0 = off (the radio shows its own). Stored.
 *                                    Status flag 0x40 = box volume arrows on.
 *       FD 08 31 05 F B VAL MASK SUM v0.11: bit override in burst frame F (0=0x290 1=0x291 2=0x292 3=0x28F),
 *                                    byte B: out = (out & ~MASK) | (VAL & MASK). MASK 0 clears it. RAM only
 *                                    (gone at power-off). For the display-icon bit scan and, later, the icons.
 *       FD 03 31 05 SUM              (no args) clears every override.
 *       FD 08 31 0F 'B' 'O' 'O' 'T' SUM  reboot into the bootloader for an update over the UART
 *                                    (src/boot/blcore.h). Status flag 0x20 = bootloader present.
 *   - instead of "Raise Tech": a 3 s "Mazda 6" welcome, then blank.
 */
#ifndef APP_H
#define APP_H

#include <stdint.h>

#include "mazda.h"
#include "raise.h"
#include "swc.h"
#include "tpms.h"

#define FW_MAJOR 0
#define FW_MINOR 11

#define APP_CYCLE_MS 100       /* 0x290/0x291/0x292/0x28F period (stock: 100 ms) */
#define APP_SLOT_MS 20         /* spacing inside the burst (stock: ~20 ms) */
#define APP_HEARTBEAT_MS 6000  /* stock FC 0B 40 heartbeat period */
#define APP_ENGINE_RPT_MS 1000 /* the radio logs every box frame to /sdcard/carLog: keep it modest */
#define APP_STATUS_RPT_MS 10000
#define APP_BTN_HOLD_MAX_MS 10000 /* clock button auto-release if the radio never sends 00 */
#define APP_FRESH_MS 1000      /* a CAN signal older than this is stale */
#define APP_VOL_ARROW_MS 2000 /* box-drawn "VOL ▲" shows this long after the last press/repeat */
#define APP_SPLASH_MS 3000     /* power-on welcome text, replaced at once by any radio text */
#define APP_MUTE_HOLD_MS 800   /* Mute held this long = "Mute held" report instead of mute */
#define APP_MODE_HOLD_MS 800   /* v0.10: MODE held this long = "MODE held" report instead of MODE (tap = on release) */
#define APP_SPLASH "  Mazda 6   " /* exactly 12 characters (version: see the FC 09 31 04 status frame) */

/* Stored settings (hal_settings_*). Changed by the radio, used from the next power-on. */
#define APP_SETTINGS_MAGIC 0x4D5A3601u /* "MZ6" v1 */
typedef struct {
    uint32_t magic;
    uint8_t splash_on;            /* 1 = show the welcome at power-on, 0 = start blank */
    char splash[MZ_TEXT_LEN];     /* the welcome text */
    uint8_t vol_arrows_off;       /* v0.9: 0 = the box draws "VOL ▲/▼" itself on Vol+/Vol- (old settings: pad = 0 = on) */
    uint8_t pad[2];
    uint32_t check;               /* magic ^ sum of the bytes above */
} app_settings_t;

typedef struct {
    uint8_t tpms_enabled;
    uint8_t volume_repeat;
    uint8_t has_bootloader; /* runs at 0x08002000 behind our bootloader: OTA updates possible */
} app_config_t;

typedef struct {
    app_config_t cfg;
    app_settings_t set;
    char text[MZ_TEXT_LEN];
    uint8_t btn_bits;
    uint32_t btn_at;
    uint32_t splash_until; /* 0 = no splash showing */
    char ovl[MZ_TEXT_LEN];
    uint32_t ovl_until;    /* 0 = no overlay */
    char snap[MZ_TEXT_LEN]; /* text of the current/last burst: 0x290 and 0x291 always carry the same text */
    uint8_t mute_state;    /* 0 idle, 1 Mute down (undecided), 2 held: report sent */
    uint32_t mute_at;
    uint8_t mode_state;    /* v0.10, like mute_state: 0 idle, 1 MODE down (undecided), 2 held: report sent */
    uint32_t mode_at;
    uint8_t btn_frames;          /* 0x28F frames sent with the current press */
    uint8_t btn_pending_release; /* release arrived before BTN_MIN_FRAMES */

    raise_rx_t rx;
    uint8_t frame[RAISE_MAX_FRAME];
    swc_t swc;
    tpms_t tpms;

    mz_engine_t eng;
    uint32_t eng_at;
    uint8_t have_eng;
    int8_t reverse; /* -1 unknown */
    uint32_t rev_at;
    uint8_t radio_hh, radio_mm; /* last FD 85 time push (informational) */

    uint32_t next_burst;
    uint8_t slot;
    uint32_t next_hb, next_eng_rpt, next_status;
    uint16_t last_adc;

    /* statistics (SWD-readable) */
    uint32_t can_rx, can_tx, can_tx_skipped, uart_frames, unknown_cmds, settings_saves;
    uint8_t ovr_val[4][8], ovr_mask[4][8]; /* v0.11: bit overrides per burst frame (0=290 1=291 2=292 3=28F), RAM only */
} app_t;

extern app_t g_app;

void app_init(app_t *a, const app_config_t *cfg, uint32_t now);
void app_tick(app_t *a, uint32_t now);
void app_on_can(app_t *a, uint16_t id, const uint8_t *d, uint8_t len, uint32_t now);
void app_on_uart_byte(app_t *a, uint8_t b, uint32_t now);
void app_on_swc_adc(app_t *a, uint16_t count, uint32_t now);

#endif
