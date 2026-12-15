#ifndef CRC32_H
#define CRC32_H
#include <stdint.h>
/* CRC-32 as zlib / java.util.zip.CRC32 / python zlib.crc32. Start with crc = 0. */
uint32_t crc32_update(uint32_t crc, const uint8_t *d, uint32_t n);
#endif
