/*
 * pkspelares protokoll: AF_UNIX SOCK_SEQPACKET på $XDG_RUNTIME_DIR/pkspelare, ett kommando per
 * rad (ett paket kan bära flera rader), ett svar per kommando.
 *
 *   play LISTA INDEX   ersätt spellistan och spela LISTA[INDEX]. LISTA är en JSON-array med
 *                      {"name","sub","url","src"} (sub och src får saknas; src är "jellyfin",
 *                      "local" eller "radio"). Svar 'ok'.
 *   pause | resume | toggle | next | prev | stop     svar 'ok'
 *   release            en annan app vill ha ljudet (skalet, '|ljud' i applistan): pausa, spara
 *                      och avsluta processen, så att libmpv och ffmpeg släpps. Svar 'ok'; sedan
 *                      stängs förbindelsen. Nästa anslutning startar en ny pkspelare (systemd
 *                      eller pkmusik), som fortsätter pausad.
 *   seek SEK           till SEK sekunder in i spåret. Svar 'ok'.
 *   volume N           0–100 (mpv:s volym, inte mixerns). Svar 'ok'.
 *   state              svar: tillståndet som en rad JSON (mu_state_json)
 *   subscribe          svar: tillståndet; sedan en rad till vid varje ändring, och för
 *                      positionen högst en gång i sekunden.
 * Fel: 'err ORSAK'. Fel vid uppspelning (filen finns inte, ingen libmpv) står i tillståndet.
 *
 * URL:erna kan innehålla Jellyfins api_key: de skickas hit men aldrig tillbaka, och loggas inte.
 */
#ifndef MU_PROTO_H
#define MU_PROTO_H

#include <stdbool.h>
#include <stddef.h>

#define MU_SOCK_NAME "pkspelare"
/* pkspelare.socket (systemd): socketen och enhetsfilen. */
#define MU_UNIT_SOCK "/run/pkspelare.sock"
#define MU_UNIT_FILE "/etc/systemd/system/pkspelare.socket"
#define MU_MSG_MAX (1 << 20) /* största paket (en lång spellista) */

struct mu_entry {
	char *name, *sub, *url, *src; /* sub och src: "" om de saknas */
};

struct mu_playlist {
	struct mu_entry *v;
	int n, cap;
};

/* Kopierar strängarna (NULL blir ""). -1 om minnet tar slut. */
int mu_playlist_add(struct mu_playlist *l, const char *name, const char *sub, const char *url, const char *src);
void mu_playlist_clear(struct mu_playlist *l);
/* Listan som en JSON-array (malloc). NULL om minnet tar slut. */
char *mu_playlist_json(const struct mu_playlist *l);
/* Lägg till raderna i arrayen i out. -1 vid trasig JSON eller en rad utan name eller url. */
int mu_playlist_parse(const char *json, size_t len, struct mu_playlist *out);

enum mu_op {
	MU_OP_PLAY,
	MU_OP_PAUSE,
	MU_OP_RESUME,
	MU_OP_TOGGLE,
	MU_OP_NEXT,
	MU_OP_PREV,
	MU_OP_SEEK,
	MU_OP_STOP,
	MU_OP_VOLUME,
	MU_OP_STATE,
	MU_OP_SUBSCRIBE,
	MU_OP_RELEASE,
};

struct mu_cmd {
	enum mu_op op;
	double num;              /* seek: sekunder, volume: 0–100 */
	int index;               /* play */
	struct mu_playlist list; /* play; mu_playlist_clear efteråt */
};

/* Tolka en rad (utan \n). 0, eller -1 med orsaken i *err (statisk text). */
int mu_cmd_parse(const char *line, struct mu_cmd *c, const char **err);
/* Raden 'play LISTA INDEX' (malloc, utan \n). NULL om minnet tar slut. */
char *mu_cmd_play(const struct mu_playlist *l, int index);

/* Det pkspelare rapporterar. Strängarna: NULL = okänd/inget. */
struct mu_state {
	int index;   /* i spellistan, -1 = inget */
	int count;   /* spellistans längd */
	bool paused;
	double dur;  /* s; 0 = okänd (radio) */
	double pos;  /* s */
	int volume;
	char *title, *sub, *src;    /* spellistans rad */
	char *media_title, *artist; /* ur filen eller strömmen (radio: låten som spelas) */
	/* Ett spår kunde inte spelas: felet som text och spårets namn. Bara i den rapport där
	 * det hände, utom när ljudutgången inte går att öppna: då står pkspelare pausad på spåret
	 * och felet ("ljudet är upptaget: …") står i varje rapport tills något spelar igen. */
	char *error, *error_title;
};

/* Som en rad JSON (malloc, utan \n). NULL om minnet tar slut. */
char *mu_state_json(const struct mu_state *s);
/* Tolka en rad; strängarna i out är malloc:ade (mu_state_clear). -1 vid trasig JSON. */
int mu_state_parse(const char *json, size_t len, struct mu_state *out);
void mu_state_clear(struct mu_state *s);

/* Tillståndsfilen: {"index":N,"position":S,"list":LISTA}. */
char *mu_saved_json(const struct mu_playlist *l, int index, double pos);
/* -1 vid trasig JSON, tom lista eller index utanför. */
int mu_saved_parse(const char *json, size_t len, struct mu_playlist *l, int *index, double *pos);

/*
 * Socketens sökväg, som skalet väljer appens XDG_RUNTIME_DIR: $XDG_RUNTIME_DIR, annars
 * /run/user/UID om den är vår, annars /tmp/pekskal-runtime-UID (skapas 0700). -1 om den inte
 * ryms eller katalogen inte är vår.
 */
int mu_sock_path(char *buf, size_t n);
/* pkspelare.socket är installerad (unit_file finns) eller lyssnar (sock är en socket): då startar
 * systemd pkspelare, och pkmusik ska använda sock och aldrig starta en egen. */
bool mu_unit_present(const char *unit_file, const char *sock);

#endif
