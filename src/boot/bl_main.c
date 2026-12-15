/*
 * Bootloader for the RZ-MZD05 box (N32G432). Lives at 0x08000000 (8 KB), written only over SWD.
 *
 * At every start it decides in a few ms:
 *   - the app asked for an update (RAM request)            -> stay  (back to the app after 60 s idle)
 *   - no valid app (record + CRC-32 + vectors)              -> stay
 *   - the app started BOOT_MAX_TRIES times without
 *     confirming (crash / watchdog loop)                    -> stay
 *   - MODE held on the steering wheel for 1.5 s at power-on -> stay  (escape hatch if an app misbehaves)
 *   - otherwise                                             -> jump to the app at 0x08002000 (~35 ms after power-on)
 * While it stays it speaks the update protocol in blcore.h on the radio UART (19200).
 * It refuses to erase or write anything outside the app area + app record (never itself, never settings).
 */
#include "blcore.h"
#include "board.h"
#include "hal.h"
#include "n32g43x.h"

#define SHARED ((volatile boot_shared_t *)BOOT_SHARED_ADDR)

/* steering ladder MODE window (12-bit counts), same as swc.c B_SKDN_MODE .. B_MODE_MUTE */
#define MODE_LO 1781u
#define MODE_HI 2435u
#define ESCAPE_SETTLE_MS 30u
#define ESCAPE_HOLD_MS 1500u

static bl_t g_bl;

const uint8_t *bl_flash_ptr(uint32_t addr) { return (const uint8_t *)addr; }

static int in_app_area(uint32_t addr, uint32_t n) { return addr >= APP_BASE && addr + n <= SETTINGS_PAGE && addr + n >= addr; }

int bl_flash_erase(uint32_t addr)
{
    if ((addr & (FLASH_PAGE_SIZE - 1u)) || !in_app_area(addr, FLASH_PAGE_SIZE)) return 0;
    IWDG_ReloadKey();
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_STS_CLRFLAG);
    int ok = FLASH_EraseOnePage(addr) == FLASH_COMPL;
    FLASH_Lock();
    IWDG_ReloadKey();
    return ok;
}

int bl_flash_write(uint32_t addr, const uint32_t *w, uint32_t n)
{
    if ((addr & 3u) || !in_app_area(addr, n * 4u)) return 0;
    int ok = 1;
    FLASH_Unlock();
    FLASH_ClearFlag(FLASH_STS_CLRFLAG);
    for (uint32_t i = 0; i < n && ok; i++) {
        if (w[i] != 0xFFFFFFFFu) ok = FLASH_ProgramWord(addr + 4u * i, w[i]) == FLASH_COMPL;
        if ((i & 63u) == 0) IWDG_ReloadKey();
    }
    FLASH_Lock();
    /* drop any cached instructions of the old image */
    FLASH->AC &= ~FLASH_AC_ICAHEN;
    FLASH->AC |= FLASH_AC_ICAHRST;
    FLASH->AC &= ~FLASH_AC_ICAHRST;
    FLASH->AC |= FLASH_AC_ICAHEN;
    return ok;
}

static void wait_ms(uint32_t ms)
{
    uint32_t t0 = hal_ms();
    while (hal_ms() - t0 < ms) IWDG_ReloadKey();
}

static int mode_held(void)
{
    board_adc_init();
    wait_ms(ESCAPE_SETTLE_MS);
    uint32_t t0 = hal_ms();
    int held = 1;
    while (hal_ms() - t0 < ESCAPE_HOLD_MS) {
        uint16_t c = board_adc_read();
        if (c < MODE_LO || c >= MODE_HI) { held = 0; break; }
        wait_ms(10);
    }
    ADC_Enable(ADC, DISABLE);
    RCC_EnableAHBPeriphClk(RCC_AHB_PERIPH_ADC, DISABLE);
    return held;
}

static void reset_chip(void)
{
    SHARED->request = 0;
    SHARED->boots = 0;
    SHARED->nboots = ~0u;
    NVIC_SystemReset(); /* if the chip ignores it, the running watchdog resets us within ~1 s */
}

static void __attribute__((noreturn)) jump_to_app(void)
{
    const volatile uint32_t *v = (const volatile uint32_t *)APP_BASE;
    SysTick->CTRL = 0;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk;
    SCB->VTOR = APP_BASE;
    __DSB();
    __ISB();
    __asm volatile("msr msp, %0\n\tbx %1" ::"r"(v[0]), "r"(v[1]));
    for (;;) {}
}

int main(void)
{
    volatile boot_shared_t *s = SHARED;
    if (s->magic != BOOT_SHARED_MAGIC || s->nboots != ~s->boots) { /* power-on: RAM is random */
        s->magic = BOOT_SHARED_MAGIC;
        s->request = 0;
        s->boots = 0;
        s->nboots = ~0u;
    }
    board_init(); /* SysTick 1 ms + the stock output levels (the app sets the same) */

    uint8_t reason = 0;
    int valid = bl_app_valid();
    if (s->request == BOOT_REQ_UPDATE) reason = BL_STAY_REQUEST;
    else if (!valid) reason = BL_STAY_NO_APP;
    else if (s->boots >= BOOT_MAX_TRIES) reason = BL_STAY_CRASHES;
    else if (mode_held()) reason = BL_STAY_KEY;

    if (!reason) {
        s->boots = s->boots + 1;
        s->nboots = ~s->boots;
        jump_to_app();
    }

    s->request = 0;
    s->boots = 0;
    s->nboots = ~0u;

    board_uart_init(19200);
    board_watchdog_init();
    RCC_EnableHsi(ENABLE); /* flash erase/program need the HSI running */
    RCC_WaitHsiStable();
    bl_init(&g_bl, reason, hal_ms());
    for (;;) {
        uint32_t now = hal_ms();
        uint8_t c;
        while (board_uart_getc(&c)) bl_on_uart_byte(&g_bl, c, hal_ms());
        bl_tick(&g_bl, now);
        if (g_bl.reboot_at && (int32_t)(hal_ms() - g_bl.reboot_at) >= 0) reset_chip();
        board_watchdog_kick();
        __WFI();
    }
}
