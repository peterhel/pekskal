/*
 * Det pknotis skickar till skalet: 'notify APP|RUBRIK|TEXT' på väckningssocketen (pekskal: ctl.h,
 * /run/pekskal-wake.sock), och vilket namn i applistan en notis hör till.
 */
#ifndef PN_NOTIFY_H
#define PN_NOTIFY_H

#include <stddef.h>

#define PN_WAKE_DEFAULT "/run/pekskal-wake.sock"
#define PN_LINE_MAX 512 /* PK_CTL_LINE_MAX: med NUL */
#define PN_REPLY_MS 1000

/*
 * Appens namn i applistan: forced om den inte är tom (PKNOTIS_APP), annars app_name och sedan
 * desktop (hinten desktop-entry) slagna i map (PKNOTIS_MAP, 'nyckel=Namn;nyckel=Namn', nycklarna
 * utan hänsyn till versaler), annars app_name, annars desktop. NULL räknas som tom. -1 om inget
 * namn finns eller det inte ryms.
 */
int pn_map(const char *map, const char *forced, const char *app_name, const char *desktop, char *out, size_t size);
/*
 * 'notify APP|RUBRIK|TEXT' i out (högst PN_LINE_MAX - 1 byte): styrtecken blir mellanslag, '|' i
 * APP och RUBRIK blir '/', och det som inte ryms kapas, texten först, utan att dela ett UTF-8-tecken.
 * Byte som inte är giltig UTF-8 blir '?'. -1 om inte ens APP ryms.
 */
int pn_line(char *out, size_t size, const char *app, const char *title, const char *body);
/* Över en ansluten SEQPACKET-socket: skicka line och vänta högst PN_REPLY_MS på svaret (i reply).
 * 0 om svaret är 'ok …'. */
int pn_exchange(int fd, const char *line, char *reply, size_t size);
/* Anslut till path, pn_exchange, stäng. Felet i reply. */
int pn_send(const char *path, const char *line, char *reply, size_t size);

#endif
