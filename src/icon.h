/*
 * App-ikoner: en PNG avkodas (stb_image, bara PNG), skalas en gång till rutans storlek och blandas
 * mot rutans färg. Kvar blir bara den skalade bilden i XRGB; originalet släpps direkt. Ingen alfa
 * vid kompositionen.
 *
 * Ett ikonnamn slås upp i ROOT/icons/hicolor/{256x256,192x192,128x128,96x96,64x64,48x48}/apps/
 * NAMN.png (största först) och sist ROOT/pixmaps/NAMN.png. ROOT är PK_ICON_ROOT utom i tester.
 */
#ifndef PK_ICON_H
#define PK_ICON_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PK_ICON_ROOT "/usr/share"
#define PK_ICON_FILE_MAX (4 << 20) /* byte */
#define PK_ICON_PX_MAX 4096        /* bredd och höjd */

/*
 * value: en absolut sökväg eller ett ikonnamn (utan '/'). Sökvägen till filen i out.
 * -1 och en rad på err om namnet inte finns, inte är ett namn eller är en SVG.
 */
int pk_icon_find(const char *value, const char *root, char *out, size_t size, FILE *err);
/*
 * Läs PNG-filen path och skala den in i w x h (sidförhållandet behålls, centrerad) med ett
 * areafilter när den krymper och linjärt när den växer. Alfa blandas mot bg (0xrrggbb), också där
 * bilden inte når. Hörnen rundas med radien radius px mot outside. Resultatet i out (w * h).
 * -1 och en rad på err om filen saknas, är trasig, större än PK_ICON_FILE_MAX eller har en sida
 * över PK_ICON_PX_MAX; out är då orörd.
 */
int pk_icon_load(const char *path, int w, int h, uint32_t bg, int radius, uint32_t outside,
		 uint32_t *out, FILE *err);

#endif
