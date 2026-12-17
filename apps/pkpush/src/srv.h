/*
 * pkpush:s lokala API: AF_UNIX SOCK_SEQPACKET (/run/pkpush.sock, pkpush.socket), ett kommando per
 * paket, ett svar per paket som börjar med 'ok' eller 'fel'.
 *
 *   register APPID     registrera (finns den: samma). Svar 'ok ENDPOINT', den URL appen ger sin
 *                      server (SERVER/upXXXX?up=1). Strömmen kopplas upp igen med det nya ämnet.
 *   unregister APPID   ta bort registreringen (och det som väntar). Svar 'ok'.
 *   list               'ok N' och en rad per app: 'APPID<tab>ENDPOINT'.
 *   listen APPID       den här anslutningen tar emot appens meddelanden: 'ok', sedan ett paket per
 *                      meddelande, 'push PRIO\n' och meddelandets byte (avkodade). Det som väntat
 *                      skickas direkt efter 'ok'. En anslutning lyssnar på en app.
 *   status             'ok ström=ansluten|ansluter|väntar|av appar=N köade=N'.
 *
 * Ett meddelande på en apps ämne går till dess lyssnare; finns ingen köas det (högst
 * PP_QUEUE_MAX, högst PP_QUEUE_S sekunder) tills appen lyssnar. I båda fallen får skalet
 * 'wake APPID [hög]' (prioritet 4-5 är hög): en fryst app tinas, en som inte kör startas.
 */
#ifndef PP_SRV_H
#define PP_SRV_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "state.h"

#define PP_CLIENTS 16
#define PP_QUEUE_MAX 64
#define PP_QUEUE_S 600
#define PP_LINE_MAX 256
#define PP_REPLY_MAX 4096
#define PP_HIGH_PRIO 4

struct pp_msg {
	char app[PP_APPID_MAX];
	int prio;
	uint64_t t_us;
	char *body;
	size_t len;
};

struct pp_srv {
	struct pp_state *st;
	const char *server; /* ur push.conf; "" = ingen: register går inte */
	struct {
		int fd; /* -1 = ledig */
		char listen[PP_APPID_MAX]; /* "" = lyssnar inte */
	} cl[PP_CLIENTS];
	struct pp_msg q[PP_QUEUE_MAX]; /* äldst först */
	int nq;
	/* Skalet: 'wake APPID [hög]'. NULL = väck inte. */
	int (*wake)(void *data, const char *app, bool high);
	void *wake_data;
	/* Ämnena har ändrats (register, unregister): strömmen ska kopplas upp igen. */
	void (*topics)(void *data);
	void *topics_data;
	/* Strömmens läge för 'status'. */
	const char *(*stream_state)(void *data);
	void *stream_data;
	FILE *log;
};

void pp_srv_init(struct pp_srv *s, struct pp_state *st, const char *server, FILE *log);
/* En ansluten klient (accept, eller en socketpair i tester). -1 om det är fullt (fd stängs). */
int pp_srv_add(struct pp_srv *s, int fd);
/* Läs och svara på det som väntar på klientens fd. now_us: för kön. */
void pp_srv_ready(struct pp_srv *s, int fd, uint64_t now_us);
/* Ett meddelande från strömmen på topic. */
void pp_srv_message(struct pp_srv *s, const char *topic, int prio, const char *body, size_t len, uint64_t now_us);
/* Stäng alla klienter och töm kön. */
void pp_srv_finish(struct pp_srv *s);

#endif
