/*
 * pkmusiks förbindelse med pkspelare (proto.h): ansluter, prenumererar och lämnar varje
 * tillstånd till en callback. Svarar ingen på socketen startas pkspelare (fork+exec, egen
 * session, inte pkmusiks eller skalets barn). Bryts förbindelsen försöker klienten igen, först
 * tätt och sedan var 2:a sekund; lost kommer först när ett försök inte når någon, så att en
 * pkspelare som avslutat sig (release) och startats igen inte syns som ett avbrott. Första försöket görs från loopen (timern), inte i
 * mu_pclient_new, så att appen hinner rita innan något händer här.
 *
 * PKSPELARE_SOCKET=N i miljön: fd N är redan ansluten (som WAYLAND_SOCKET); används först.
 */
#ifndef MU_PCLIENT_H
#define MU_PCLIENT_H

#include <stdbool.h>

#include "proto.h"

struct mu_pclient_cb {
	void *data;
	void (*state)(void *data, const struct mu_state *s);
	/* Förbindelsen gick inte att få (också efter att den brutits). Kommer en gång per avbrott. */
	void (*lost)(void *data);
};

struct mu_pclient;

/* sock: socketens sökväg. spelare: pkspelare att starta (NULL = starta inte), med --ao ao. */
struct mu_pclient *mu_pclient_new(const char *sock, const char *spelare, const char *ao, struct mu_pclient_cb cb);
void mu_pclient_free(struct mu_pclient *c);
/* Läs i poll: förbindelsen (-1 om ingen) och omförsökstimern. Anropa mu_pclient_dispatch när
 * någon av dem är läsbar. */
int mu_pclient_fd(const struct mu_pclient *c);
int mu_pclient_timer_fd(const struct mu_pclient *c);
void mu_pclient_dispatch(struct mu_pclient *c);
bool mu_pclient_connected(const struct mu_pclient *c);
/* Skicka en rad. -1 om förbindelsen saknas eller inte tar emot. */
int mu_pclient_send(struct mu_pclient *c, const char *line);

#endif
