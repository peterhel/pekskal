/*
 * Registreringarna: en app (APPID) har ett eget ntfy-ämne, 'up' och 14 slumptecken. Endpointen
 * som appen ger sin server är SERVER/ÄMNE?up=1 (UnifiedPush enligt ntfy). Sparas i
 * ~/.local/state/pkpush.json (atomiskt: .tmp och rename), med id:t på det senaste meddelandet
 * så att strömmen efter en omstart hämtar det som kom under tiden (ntfy 'since').
 *
 *   {"since":"ID","apps":[{"app":"APPID","topic":"upXXXXXXXXXXXXXX"}]}
 */
#ifndef PP_STATE_H
#define PP_STATE_H

#include <stdbool.h>
#include <stdio.h>

#define PP_STATE_FILE ".local/state/pkpush.json" /* under hemmet */
#define PP_APPS_MAX 32
#define PP_APPID_MAX 64
#define PP_TOPIC_MAX 24
#define PP_TOPIC_RAND 14
#define PP_ID_MAX 32

struct pp_reg {
	char app[PP_APPID_MAX];
	char topic[PP_TOPIC_MAX];
};

struct pp_state {
	struct pp_reg r[PP_APPS_MAX];
	int n;
	char since[PP_ID_MAX]; /* "" = inget meddelande sett */
	char path[512];        /* "" = sparas inte */
};

/* APPID: 1-63 tecken A-Z a-z 0-9 . _ - (samma som skalets '|push='). */
bool pp_appid_ok(const char *s);
/* Läs path (saknas den: tomt). Trasiga poster hoppas över med en rad på err. -1 om filen finns men
 * inte gick att läsa eller tolka. path sparas för pp_state_save. */
int pp_state_load(struct pp_state *s, const char *path, FILE *err);
/* Skriv till path. 0, eller -1 med orsaken på err. Utan path: 0. */
int pp_state_save(struct pp_state *s, FILE *err);
/* Registrera app (finns den: samma ämne). Index, -1 om listan är full eller appid är ogiltigt. */
int pp_state_register(struct pp_state *s, const char *app);
/* Index för app, eller -1. */
int pp_state_find(const struct pp_state *s, const char *app);
/* Index för ämnet, eller -1. */
int pp_state_find_topic(const struct pp_state *s, const char *topic);
/* Ta bort app. -1 om den inte fanns. */
int pp_state_unregister(struct pp_state *s, const char *app);
/* Endpointen för registrering i hos server. */
void pp_state_endpoint(const struct pp_state *s, int i, const char *server, char *out, size_t size);

#endif
