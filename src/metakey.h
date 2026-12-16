/*
 * Windows-knappen (KEY_LEFTMETA) på en egen enhet, på plattan 'gpio-keys'. Pekskärmens hemknapp
 * kommer i stället i pekskärmens ström (touch.h, key_cb). Knappen tas ifrån andra (EVIOCGRAB), så
 * att ingen annan ser den; den går aldrig vidare till någon app.
 */
#ifndef PK_METAKEY_H
#define PK_METAKEY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/*
 * path, eller (NULL) den första /dev/input/event* med KEY_LEFTMETA som inte är samma enhet som
 * någon fd i skip (pekskärmen, volymknapparna, strömknappen; -1 = ingen). Går den inte att ta
 * används den ändå (en rad i loggen). -1 om ingen.
 */
int pk_metakey_open(const char *path, const int *skip, int nskip, FILE *log);
/*
 * Läs allt på fd:n (icke-blockerande); press(data) för varje tryck ned (inte upprepning eller
 * släpp). Efter SYN_DROPPED slängs allt till nästa SYN_REPORT. -1 om enheten försvann.
 */
int pk_metakey_read(int fd, bool *dropped, void (*press)(void *data), void *data);

#endif
