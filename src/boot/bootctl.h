/*
 * Flash layout + the RAM handshake shared by the bootloader (src/boot/) and the app (src/board/).
 * Since v0.6 the box carries our own small bootloader so later app updates go over the radio UART
 * (no Pico / SWD). The bootloader itself is only ever written over SWD.
 *
 *   0x08000000  bootloader       8 KB  (never written over the air)
 *   0x08002000  app             52 KB  (vector table first; VTOR = 0x08002000)
 *   0x0800F000  app record       2 KB  (app_rec_t: written LAST after a full CRC check)
 *   0x0800F800  settings         2 KB  (app settings, welcome text; kept across updates)
 *   0x08010000  unused (128 KB part; the layout also fits a 64 KB part)
 *
 *   RAM 0x20007FF0..0x20007FFF  boot_shared_t (above the stack; neither startup clears it)
 */
#ifndef BOOTCTL_H
#define BOOTCTL_H

#include <stdint.h>

#define BL_VERSION 1

#define FLASH_PAGE_SIZE 0x800u
#define BL_BASE 0x08000000u
#define APP_BASE 0x08002000u
#define APP_REC_ADDR 0x0800F000u
#define SETTINGS_PAGE 0x0800F800u
#define APP_MAX_SIZE (APP_REC_ADDR - APP_BASE) /* 52 KB = 26 pages */
#define APP_MAX_PAGES (APP_MAX_SIZE / FLASH_PAGE_SIZE)

#define RAM_BASE 0x20000000u
#define RAM_END 0x20008000u

#define APP_REC_MAGIC 0x50414243u /* "CBAP" */
typedef struct {
    uint32_t magic;
    uint32_t len;  /* app image bytes from APP_BASE, multiple of 4 */
    uint32_t crc;  /* CRC-32 (zlib / java.util.zip) of those bytes */
    uint32_t ncrc; /* ~crc */
} app_rec_t;

#define BOOT_SHARED_ADDR 0x20007FF0u
#define BOOT_SHARED_MAGIC 0xB007CAFEu
#define BOOT_REQ_UPDATE 0x55504454u /* "UPDT": app asks the bootloader to stay for an update */
#define BOOT_MAX_TRIES 3            /* app starts without a confirm before the bootloader stays */
#define BOOT_CONFIRM_MS 10000       /* app confirms a good start after running this long */
typedef struct {
    uint32_t magic;
    uint32_t request;
    uint32_t boots;  /* app starts since the last confirm */
    uint32_t nboots; /* ~boots */
} boot_shared_t;

/* Why the bootloader stayed (FC 09 31 06 01 .. reason) */
enum { BL_STAY_REQUEST = 1, BL_STAY_NO_APP = 2, BL_STAY_CRASHES = 3, BL_STAY_KEY = 4 };

#endif
