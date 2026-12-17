/*
 * ~/.config/pekskal/push.conf: rader "nyckel = värde", # börjar en kommentarsrad.
 *   server     = https://ntfy.example.org   (ntfy-servern, utan avslutande /; http:// i tester)
 *   token_file = ~/.config/pekskal/ntfy.token  (valfri: åtkomsttoken, en rad; ska vara 0600 och
 *                                               vår, annars läses den inte. Loggas aldrig.)
 *   keepalive  = 110                         (sekunder utan något från servern, inte ens ntfy:s
 *                                             keepalive (45 s), innan strömmen kopplas ned och
 *                                             upp igen)
 *   wake_sock  = /run/pekskal-wake.sock      (skalets väckningssocket, "" = väck inte)
 */
#ifndef PP_CONF_H
#define PP_CONF_H

#include <stdbool.h>
#include <stdio.h>

#define PP_CONF_FILE ".config/pekskal/push.conf" /* under hemmet */
#define PP_KEEPALIVE_S 110
#define PP_WAKE_SOCK "/run/pekskal-wake.sock"
#define PP_URL_MAX 256
#define PP_TOKEN_MAX 512

struct pp_conf {
	char server[PP_URL_MAX];     /* "" = ingen server: ingen ström */
	char token_file[PP_URL_MAX]; /* "" = ingen token */
	int keepalive_s;
	char wake_sock[PP_URL_MAX];
};

/* Standardvärden, sedan raderna i text. home ersätter ~ i token_file. Felaktiga rader: en rad på
 * err, hoppas över. */
void pp_conf_parse(struct pp_conf *c, const char *text, const char *home, FILE *err);
/* Läs filen (saknas den: bara standardvärden). -1 om den finns men inte gick att läsa. */
int pp_conf_load(struct pp_conf *c, const char *path, const char *home, FILE *err);
/*
 * Läs token ur path till tok (en rad, utan radslut). Filen ska vara en vanlig fil som vi äger,
 * utan rättigheter för grupp och andra; annars -1 och orsaken på err (aldrig innehållet).
 */
int pp_token_read(const char *path, char *tok, size_t size, FILE *err);

#endif
