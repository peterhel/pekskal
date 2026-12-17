/*
 * Den enda nätanslutningen: en långlivad GET SERVER/ÄMNE1,ÄMNE2,…/json mot ntfy med alla
 * registrerade ämnen, via libcurl (multi, i pkpush:s enda loop). Ingen timer medan den är
 * uppkopplad utom keepalive-tiden: ntfy skickar en keepalive-rad var 45 s, och har inget kommit
 * på conf->keepalive_s sekunder kopplas den ned och upp igen. TCP keepalive är på (döda
 * förbindelser när radion tappat nätet).
 *
 * Går anslutningen ned: ny efter 1, 2, 4 … högst PP_BACKOFF_MAX_S sekunder; 'open' från servern
 * nollställer. Med ?since= hämtas det som kom under tiden: id:t på det senaste meddelandet, eller
 * (inget sett än) tiden då pkpush startade. Ändras ämnena kopplas den upp igen direkt. Inga
 * ämnen, eller ingen server: ingen anslutning alls.
 */
#ifndef PP_STREAM_H
#define PP_STREAM_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include <curl/curl.h>

#include "conf.h"
#include "ntfy.h"
#include "state.h"

#define PP_BACKOFF_MAX_S 60
#define PP_CONNECT_TIMEOUT_S 30

typedef void (*pp_stream_msg_fn)(void *data, const char *topic, int prio, const char *body, size_t len);

struct pp_stream {
	CURLM *multi;
	CURL *easy; /* NULL = ingen anslutning */
	struct curl_slist *hdrs;
	struct pp_ntfy parser;
	const struct pp_conf *conf;
	struct pp_state *st;
	char token[PP_TOKEN_MAX]; /* "" = ingen; loggas aldrig */
	enum { PP_STREAM_OFF, PP_STREAM_WAIT, PP_STREAM_CONNECTING, PP_STREAM_OPEN } state;
	bool restart;       /* ämnena har ändrats */
	uint64_t next_us;   /* WAIT: nästa försök */
	uint64_t rx_us;     /* senaste byte från servern (eller anslutningens start) */
	int backoff_s;
	time_t start_time;  /* since= när inget meddelande setts */
	char url[4096];
	char err[CURL_ERROR_SIZE];
	int connects;       /* antal uppkopplingar (tester) */
	pp_stream_msg_fn on_msg;
	void *msg_data;
	FILE *log;
};

/* conf och st ska leva lika länge som strömmen. Token läses här (pp_token_read). -1 vid fel. */
int pp_stream_init(struct pp_stream *s, const struct pp_conf *conf, struct pp_state *st, pp_stream_msg_fn on_msg,
		   void *msg_data, FILE *log);
/* Ämnena har ändrats, eller vi har sovit: koppla upp igen vid nästa pp_stream_step. */
void pp_stream_topics(struct pp_stream *s);
/* ms till nästa gång pp_stream_step behövs (utöver aktivitet på curls fd:er), -1 = aldrig. */
int pp_stream_timeout_ms(const struct pp_stream *s, uint64_t now_us);
/* Vänta på curls fd:er och extra (som curl_multi_poll), högst timeout_ms. */
int pp_stream_poll(struct pp_stream *s, struct curl_waitfd *extra, unsigned n, int timeout_ms);
/* Låt curl arbeta, koppla upp, ned och igen enligt tiderna. */
void pp_stream_step(struct pp_stream *s, uint64_t now_us);
/* "av", "väntar", "ansluter" eller "ansluten". */
const char *pp_stream_state(const struct pp_stream *s);
void pp_stream_finish(struct pp_stream *s);

#endif
