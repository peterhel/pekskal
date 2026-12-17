/*
 * 'wake APPID [hög]' till skalets väckningssocket (pekskal: ctl.h, /run/pekskal-wake.sock). Skalet
 * tinar appen, tänder skärmen vid hög prioritet och startar appen om den inte kör. Svaret väntas
 * högst PP_WAKE_REPLY_MS och loggas om det är ett fel.
 */
#ifndef PP_WAKE_H
#define PP_WAKE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define PP_WAKE_REPLY_MS 1000

/* Över en ansluten SEQPACKET-socket: skicka, vänta på svaret (i reply). 0 om svaret är 'ok …'. */
int pp_wake_exchange(int fd, const char *app, bool high, char *reply, size_t size);
/* Anslut till path, pp_wake_exchange, stäng. Fel och 'fel …'-svar på log. */
int pp_wake_send(const char *path, const char *app, bool high, FILE *log);

#endif
