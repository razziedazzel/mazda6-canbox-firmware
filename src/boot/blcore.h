/*
 * Bootloader update protocol, hardware-free (also compiled for the PC tests).
 *
 * Radio -> box (Raise framing, HDR FD, CMD 0x31; frames <= 40 bytes so the app's parser takes them too):
 *   FD 08 31 0F 'B' 'O' 'O' 'T' SUM        app: reboot into the bootloader and stay   bootloader: send hello now
 *   FD 04 31 13 SUM                        START: erase the app record (the app is invalid from here on)
 *   FD LEN 31 10 PG OFH OFL d0..dN SUM     page data: N = 4..32 bytes (multiple of 4) at byte offset OF in page PG
 *   FD 09 31 11 PG C3 C2 C1 C0 SUM         COMMIT page PG (app page, 0 = 0x08002000): all 2048 bytes received
 *                                          and CRC-32 C (big-endian) of the 2048 bytes -> erase, program, verify
 *   FD 0D 31 12 L3 L2 L1 L0 C3 C2 C1 C0 SUM FINISH: image is L bytes with CRC-32 C -> check flash, write record,
 *                                          reboot into the new app ~0.3 s later
 *   FD 04 31 14 SUM                        REBOOT now (into the app if it is valid)
 *
 * Box -> radio: FC 09 31 06 EV P1 P2 P3 P4 SUM (the shape the radio's car service passes through)
 *   EV 01 hello  (every 1 s)  P1 BL_VERSION  P2 why it stayed (bootctl.h)  P3 1 = valid app  P4 last error
 *   EV 02 page ok             P1 page
 *   EV 03 page error          P1 page  P2 error
 *   EV 04 finish ok           P1..P2 image length / 256 (hi, lo)
 *   EV 05 finish error        P2 error
 *   EV 06 started             P1 APP_MAX_PAGES  P2 page size / 256  P3 BL_VERSION
 */
#ifndef BLCORE_H
#define BLCORE_H

#include <stdint.h>

#include "bootctl.h"
#include "raise.h"

enum {
    BL_EV_HELLO = 1, BL_EV_PAGE_OK, BL_EV_PAGE_ERR, BL_EV_DONE, BL_EV_DONE_ERR, BL_EV_STARTED,
};
enum {
    BL_ERR_NONE = 0,
    BL_ERR_NOT_STARTED = 1,
    BL_ERR_MISSING = 2,  /* commit before all 2048 bytes of the page arrived */
    BL_ERR_CRC = 3,      /* page / image CRC mismatch */
    BL_ERR_ERASE = 4,
    BL_ERR_PROGRAM = 5,  /* program or read-back verify failed */
    BL_ERR_RANGE = 6,    /* page / length / offset out of range */
    BL_ERR_VECTORS = 7,  /* image does not look like an app linked for 0x08002000 */
};

/* What blcore needs from the hardware (src/boot/bl_main.c, or the PC test). */
int bl_flash_erase(uint32_t addr);                             /* erase one 2 KB page; 1 = ok */
int bl_flash_write(uint32_t addr, const uint32_t *w, uint32_t n); /* program n words; 1 = ok */
const uint8_t *bl_flash_ptr(uint32_t addr);                    /* read access to flash */
void hal_uart_send(const uint8_t *d, uint8_t n);

#define BL_HELLO_MS 1000
#define BL_HEARTBEAT_MS 6000
#define BL_IDLE_BACK_MS 60000 /* entered on request, nothing started: back to the app after this */
#define BL_REBOOT_DELAY_MS 300

typedef struct {
    uint8_t reason, started, last_err;
    int16_t page;                 /* page held in buf, -1 none */
    uint8_t have[FLASH_PAGE_SIZE / 4 / 8]; /* bitmap of received words */
    uint32_t buf[FLASH_PAGE_SIZE / 4];
    uint32_t next_hello, next_hb, last_cmd_at;
    uint32_t reboot_at;           /* != 0: main resets the chip at this time */
    raise_rx_t rx;
    uint8_t frame[RAISE_MAX_FRAME];
    uint32_t pages_ok, page_errs;
} bl_t;

/* 1 if a valid app is installed (record + CRC + vector sanity). */
int bl_app_valid(void);
/* basic check of an image's first two words (initial SP, reset vector) */
int bl_vectors_ok(uint32_t sp, uint32_t reset, uint32_t len);

void bl_init(bl_t *b, uint8_t reason, uint32_t now);
void bl_on_uart_byte(bl_t *b, uint8_t c, uint32_t now);
void bl_tick(bl_t *b, uint32_t now);

#endif
