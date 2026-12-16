/*
 * JSON via jsmn: tolka till tokens och läs värden ur dem, och skriv strängar med rätt escape.
 * Används av Jellyfin-svaren (jf.c) och pkspelares protokoll (proto.c).
 */
#ifndef MU_JSON_H
#define MU_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define JSMN_HEADER
#define JSMN_STRICT
#include "jsmn.h"

struct mu_json {
	const char *s;
	jsmntok_t *t;
	int n;
};

/* Tolka s (len byte). -1 vid trasig JSON eller slut på minne; annars mu_json_free efteråt. */
int mu_json_parse(struct mu_json *j, const char *s, size_t len);
void mu_json_free(struct mu_json *j);
/* Index efter token i och allt under den. */
int mu_json_skip(const struct mu_json *j, int i);
/* Värdets index för nyckeln key i objektet obj, -1 om den saknas (eller obj inte är ett objekt). */
int mu_json_get(const struct mu_json *j, int obj, const char *key);
/* Strängen i token i, avkodad till UTF-8 (malloc). Styrtecken blir mellanslag. NULL om fel typ. */
char *mu_json_str(const struct mu_json *j, int i);
/* Talet i token i; def om token saknas eller inte är ett tal. */
double mu_json_num(const struct mu_json *j, int i, double def);
/* true/false i token i; def om token saknas eller är något annat. */
bool mu_json_bool(const struct mu_json *j, int i, bool def);

/* s som en JSON-sträng med citattecken; NULL blir null. Ogiltig UTF-8 skrivs som U+FFFD. */
void mu_json_put_str(FILE *f, const char *s);

#endif
