/*
 * The real bootloader protocol code (blcore.c) on the PC, talking on stdin/stdout, with a simulated
 * flash. Lets the radio-side updaters (tools/ota.py --pipe, the Car app's BoxUpdater) be tested
 * end-to-end without a box.   build/bl_sim [drop_every_n_bytes] ; writes build/bl_sim_flash.bin at exit.
 * Starts as the APP (answers only FD 08 31 0F BOOT, by "rebooting" into the bootloader), then the
 * bootloader; after a good FINISH it "reboots" into the app and sends an app status frame.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "blcore.h"

static uint8_t flash[0x10000];
#define F(a) (flash + ((a) - 0x08000000u))
const uint8_t *bl_flash_ptr(uint32_t a) { return F(a); }
int bl_flash_erase(uint32_t a)
{
    if (a < APP_BASE || a >= SETTINGS_PAGE) return 0;
    memset(F(a), 0xFF, FLASH_PAGE_SIZE);
    return 1;
}
int bl_flash_write(uint32_t a, const uint32_t *w, uint32_t n)
{
    if (a < APP_BASE || a + 4 * n > SETTINGS_PAGE) return 0;
    memcpy(F(a), w, 4 * n);
    return 1;
}
void hal_uart_send(const uint8_t *d, uint8_t n)
{
    if (write(1, d, n) != n) exit(3);
}
static uint32_t ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000);
}

int main(int argc, char **argv)
{
    int drop = argc > 1 ? atoi(argv[1]) : 0;
    memset(flash, 0xFF, sizeof flash);
    fcntl(0, F_SETFL, O_NONBLOCK);
    static bl_t bl;
    raise_rx_t rx;
    uint8_t fr[RAISE_MAX_FRAME];
    raise_rx_init(&rx);
    int in_app = 1, done = 0;
    long nbytes = 0;
    uint32_t t_status = ms();
    for (;;) {
        uint8_t buf[256];
        ssize_t n = read(0, buf, sizeof buf);
        if (n == 0) break;
        for (ssize_t i = 0; i < n; i++) {
            if (drop && ++nbytes % drop == 0) continue; /* a lost byte on the line */
            if (in_app) {
                uint8_t k = raise_rx_byte(&rx, buf[i], fr);
                if (k == 9 && fr[2] == 0x31 && fr[3] == 0x0F && !memcmp(fr + 4, "BOOT", 4)) {
                    in_app = 0;
                    bl_init(&bl, done ? BL_STAY_REQUEST : BL_STAY_NO_APP, ms());
                }
            } else {
                bl_on_uart_byte(&bl, buf[i], ms());
            }
        }
        uint32_t now = ms();
        if (!in_app) {
            bl_tick(&bl, now);
            if (bl.reboot_at && (int32_t)(now - bl.reboot_at) >= 0) {
                in_app = 1;
                done = bl_app_valid();
                t_status = now;
            }
        } else if (done && now - t_status > 500) { /* the new app's status frame: fw 0.6, flag 0x20 */
            uint8_t p[6] = {0x04, 0, 6, 0x20, 0x0D, 0x80}, f[12];
            hal_uart_send(f, raise_build(f, 0xFC, 0x31, p, 6));
            t_status = now + 100000;
        }
        usleep(1000);
    }
    FILE *o = fopen("build/bl_sim_flash.bin", "wb");
    fwrite(flash, 1, sizeof flash, o);
    fclose(o);
    fprintf(stderr, "bl_sim: app valid %d, pages ok %u, page errors %u\n", bl_app_valid(), bl.pages_ok, bl.page_errs);
    return 0;
}
