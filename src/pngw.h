/*
 * PNG utan zlib: RGB 8 bitar, filter 0, deflate med okomprimerade block (stored), CRC32 och
 * Adler32. Skrivs med write(2) i bitar genom en liten buffert, utan stdio och malloc, så att den
 * går i en barnprocess efter fork. 800x1280 blir 3 MB.
 */
#ifndef PK_PNGW_H
#define PK_PNGW_H

#include <stddef.h>
#include <stdint.h>

#include "fb.h"

#define PK_PNG_MAX_W 65535 /* bredd och höjd */

/* CRC32 som i PNG (och zlib): börja med 0. */
uint32_t pk_crc32(uint32_t crc, const void *p, size_t n);
/* Adler32 som i zlib: börja med 1. */
uint32_t pk_adler32(uint32_t adler, const void *p, size_t n);
/* Filens storlek i byte för en bild w x h. */
size_t pk_png_size(int w, int h);
/* Skriv fb som PNG på fd. 0 vid lyckat, -1 vid skrivfel eller för stor bild (errno satt). */
int pk_png_write(int fd, const struct pk_fb *fb);

#endif
