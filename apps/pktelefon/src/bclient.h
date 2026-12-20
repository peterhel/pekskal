/*
 * Förbindelsen med baresips ctrl_tcp (ctrl.h): TCP till 127.0.0.1:4444, icke-blockerande. Svarar
 * ingen körs startskriptet (standard ~/.baresip/start.sh, som startar baresip i bakgrunden om den
 * inte kör), högst var 5:e sekund, och klienten försöker igen: tätt en stund efter en start,
 * annars var 2:a sekund. Skriptet är appens barn bara tills det startat baresip; baresip lever
 * vidare när appen avslutas. Första försöket görs från loopen (timern), så att appen hinner rita.
 *
 * Efter varje anslutning frågas registreringen (reginfo, token PT_TOK_REGINFO) och samtalen som
 * redan finns (listcalls, token PT_TOK_LISTCALLS): appen kan starta medan det ringer.
 */
#ifndef PT_BCLIENT_H
#define PT_BCLIENT_H

#include <stdbool.h>

#include "ctrl.h"

struct pt_bclient_cb {
	void *data;
	void (*msg)(void *data, const struct pt_msg *m);
	/* up: förbindelsen kom upp. false: den gick inte att få, eller bröts (en gång per avbrott). */
	void (*link)(void *data, bool up);
};

struct pt_bclient;

/* host:port; start = skriptet som startar baresip (NULL eller "" = starta inte). */
struct pt_bclient *pt_bclient_new(const char *host, int port, const char *start, struct pt_bclient_cb cb);
void pt_bclient_free(struct pt_bclient *c);
/* I poll: förbindelsen (-1 om ingen; POLLOUT medan anslutningen pågår, se pt_bclient_events) och
 * timern. pt_bclient_dispatch när någon av dem har något. */
int pt_bclient_fd(const struct pt_bclient *c);
short pt_bclient_events(const struct pt_bclient *c);
int pt_bclient_timer_fd(const struct pt_bclient *c);
void pt_bclient_dispatch(struct pt_bclient *c);
bool pt_bclient_up(const struct pt_bclient *c);
/* Skicka ett kommando (ctrl.h). -1 utan förbindelse. */
int pt_bclient_send(struct pt_bclient *c, const char *cmd, const char *params, const char *token);

#endif
