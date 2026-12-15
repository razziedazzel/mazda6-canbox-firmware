#include "app.h"
#include "board.h"
#include "bootctl.h"
#include "hal.h"
#include "n32g43x.h"

/* Frames we need from can1 (hardware list filter): engine, body/reverse, TPMS reply, other testers */
static const uint16_t k_rx_ids[4] = {MZ_ID_ENGINE, MZ_ID_BODY, TPMS_RESP_ID, TPMS_REQ_ID};

int main(void)
{
    board_init();
    board_can_init(k_rx_ids); /* first: the display wants frames ASAP */
    board_uart_init(19200);
    board_adc_init();

    /* volume_repeat 1 (owner, 2026-12-13): a held Vol key repeats, faster the longer it is held.
     * The radio itself does not repeat held keys (a 0.75 s hold gave one step on 2026-11-18). */
    const app_config_t cfg = {.tpms_enabled = 1, .volume_repeat = 1, .has_bootloader = (uint8_t)board_has_bootloader()};
    app_init(&g_app, &cfg, hal_ms());
    board_watchdog_init();

    uint32_t next_adc = 0;
    int confirmed = 0;
    for (;;) {
        uint32_t now = hal_ms();
        uint8_t b;
        while (board_uart_getc(&b)) app_on_uart_byte(&g_app, b, now);

        uint16_t id;
        uint8_t d[8], len;
        while (board_can_recv(&id, d, &len)) app_on_can(&g_app, id, d, len, now);

        if ((int32_t)(now - next_adc) >= 0) {
            next_adc = now + 5;
            app_on_swc_adc(&g_app, board_adc_read(), now);
        }
        app_tick(&g_app, now);
        if (!confirmed && now >= BOOT_CONFIRM_MS) { /* ran fine this long: not a crash loop */
            board_boot_confirm();
            confirmed = 1;
        }
        board_watchdog_kick();
        __WFI(); /* SysTick (1 ms) or the UART wakes us */
    }
}
