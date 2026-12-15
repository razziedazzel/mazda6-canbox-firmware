/*
 * Raise RZ-MZD05 board: Nations N32G432 (LQFP-48, relabelled "Pocket Link N12"; DBG_ID 0x31244317,
 * 128 KB flash, 32 KB SRAM), 24 MHz crystal, one SOIC-8 CAN transceiver on can1 (MS-CAN 125k),
 * radio UART 19200 on the white pair, steering ladder on the green wire (~991 ohm pull-up to 3.3 V).
 *
 * Pin map READ LIVE from the running stock firmware over SWD on 2026-12-13 (GPIO/AFIO/USART/CAN/ADC
 * registers; stock-register-snapshot-20261213.txt):
 *   USART1  PA9 = TX (AF4)  PA10 = RX (AF4, pull-up)          19200 8N1 -> radio
 *   CAN     PA11 = RX (AF1, pull-up)  PA12 = TX (AF1)           125 kbit/s
 *   ADC     PA3 ch4 (green wire) + PB1 ch10 (2nd input), analog                   steering ladder
 *   outputs stock drives: PA2=1 PA4=1 PA6=1 PB0=0 PB12=0 PB13=1 PC13=1 (one is likely the CAN
 *           transceiver's standby/enable; we copy them all). PA5/PA7 = SPI1 (nothing needed).
 */
#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

void board_init(void);              /* clocks, SysTick 1 ms, stock output levels */
uint32_t board_sysclk(void);
int board_hse_ok(void);

void board_uart_init(uint32_t baud);
int board_uart_getc(uint8_t *b);    /* 1 if a byte was waiting */
uint32_t board_uart_overflows(void);

/* filter_ids: NULL = accept everything, else 4 standard IDs. Returns 1 if the controller came up. */
int board_can_init(const uint16_t *filter_ids);
int board_can_recv(uint16_t *id, uint8_t *d, uint8_t *len);

void board_adc_init(void);
uint16_t board_adc_read(void);      /* lower of the two ladder inputs (PA3 ch4, PB1 ch10) */

void board_watchdog_init(void);
void board_watchdog_kick(void);

int board_has_bootloader(void);     /* 1 = running at 0x08002000 behind our bootloader */
void board_boot_confirm(void);      /* tell the bootloader this app start went fine */

#endif
