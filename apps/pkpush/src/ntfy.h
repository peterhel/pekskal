/*
 * ntfy:s JSON-ström (GET SERVER/ÄMNE1,ÄMNE2/json): en JSON-rad per händelse,
 *   {"id":"…","time":…,"event":"open"|"keepalive"|"message"|"poll_request","topic":"…",
 *    "message":"…","priority":1-5,"encoding":"base64"}
 * Bytena matas in i den ordning de kommer, i bitar av vilken storlek som helst; varje hel rad blir
 * en händelse. Ett binärt UnifiedPush-meddelande kommer base64-kodat ("encoding":"base64") och
 * avkodas här, så att appen får exakt de byte som skickades.
 */
#ifndef PP_NTFY_H
#define PP_NTFY_H

#include <stdbool.h>
#include <stddef.h>

#define PP_NTFY_LINE_MAX 16384 /* ntfy:s meddelanden är högst 4096 byte (base64: ~5.5k) */

enum pp_ntfy_type { PP_NTFY_OPEN, PP_NTFY_KEEPALIVE, PP_NTFY_MESSAGE, PP_NTFY_OTHER };

struct pp_ntfy_event {
	enum pp_ntfy_type type;
	const char *id;    /* "" om saknas */
	const char *topic; /* "" om saknas */
	const char *body;  /* meddelandet (avkodat), body_len byte; "" utom för MESSAGE */
	size_t body_len;
	int priority;      /* 1-5, 3 om saknas */
};

typedef void (*pp_ntfy_cb)(void *data, const struct pp_ntfy_event *ev);

struct pp_ntfy {
	char line[PP_NTFY_LINE_MAX];
	size_t len;
	bool skipping; /* raden blev för lång: släng till nästa radslut */
	int bad;       /* rader som inte gick att tolka (för loggen och tester) */
	pp_ntfy_cb cb;
	void *data;
};

void pp_ntfy_init(struct pp_ntfy *p, pp_ntfy_cb cb, void *data);
/* Börja om (ny anslutning): en halv rad slängs. */
void pp_ntfy_reset(struct pp_ntfy *p);
void pp_ntfy_feed(struct pp_ntfy *p, const char *buf, size_t len);
/* Avkoda base64 (standard, med eller utan =) från in till out (minst len*3/4+3 byte). Antal byte,
 * -1 vid ogiltiga tecken. */
long pp_base64_decode(const char *in, size_t len, unsigned char *out);

#endif
