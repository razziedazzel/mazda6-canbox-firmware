/*
 * What the portable core needs from the hardware. Implemented by src/board/ (N32G432) and by
 * test/sim.c (PC replay/simulation). Keep this tiny.
 */
#ifndef HAL_H
#define HAL_H

#include <stdint.h>

uint32_t hal_ms(void); /* free-running milliseconds since power-on */

/* Queue one standard-ID data frame. Returns 1 if accepted, 0 if all mailboxes are busy
 * (the frame is then simply skipped; periodic frames come round again in 100 ms). */
int hal_can_send(uint16_t id, const uint8_t *d, uint8_t len);

/* Queue bytes for the radio UART. Never blocks; drops (and counts) on overflow. */
void hal_uart_send(const uint8_t *d, uint8_t n);

/* Settings kept across power-offs (one small block in the box's flash).
 * load: copies n bytes into buf (whatever is stored, 0xFF if never written).
 * save: erases + writes n bytes (n <= 256, multiple of 4). Slow (~40 ms): call only on a change. */
void hal_settings_load(void *buf, uint16_t n);
void hal_settings_save(const void *buf, uint16_t n);

/* Reboot into the bootloader and stay there for an update over the UART (src/boot/blcore.h).
 * Does not return on the box. */
void hal_enter_bootloader(void);

#endif
