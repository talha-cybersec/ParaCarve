/* crc32.h - CRC-32 (IEEE 802.3, as used by PNG and ZIP), slicing-by-8. */
#ifndef PC_CRC32_H
#define PC_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Usage: c = crc32_update(0xFFFFFFFFu, p, n); ... ; final = c ^ 0xFFFFFFFFu */
/* Build the lookup tables. Call once before any threads start. */
void crc32_init(void);
uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n);

#endif
