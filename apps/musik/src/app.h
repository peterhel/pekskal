/*
 * Appens logik: vilka vyer som finns (källor → album → spår, källor → radio), vad ett tryck gör,
 * och vad spelaren visar. Nät och uppspelning (pkspelare) går via mu_ops, så att allt detta kan
 * köras i värdtesterna utan Wayland, curl eller pkspelare.
 */
#ifndef MU_APP_H
#define MU_APP_H

#include <stdbool.h>
#include <stddef.h>

#include "conf.h"
#include "list.h"
#include "proto.h"
#include "ui.h"

struct mu_ops {
	void *data;
	/* Hämta url med huvudet hdr; svaret till mu_app_fetched med samma gen. */
	void (*fetch)(void *data, unsigned gen, const char *url, const char *hdr);
	/* Avbryt pågående hämtningar; deras svar kommer aldrig. */
	void (*cancel)(void *data);
	/* Ersätt spellistan och börja spela l->v[start]. -1 om pkspelare inte nås. */
	int (*play)(void *data, const struct mu_playlist *l, int start);
	void (*toggle)(void *data);
	void (*prev)(void *data);
	void (*next)(void *data);
	void (*seek)(void *data, double frac);
};

/* Spelarens rad när uppspelningen inte kunde starta, och när pkspelare inte svarar. */
#define MU_CANT_PLAY "Kan inte spela"
#define MU_NO_PLAYER "Spelaren svarar inte"

enum mu_view { MU_V_SOURCES, MU_V_ALBUMS, MU_V_TRACKS };
enum mu_src { MU_SRC_JELLYFIN, MU_SRC_LOCAL, MU_SRC_RADIO };

/* Så länge ett uppspelningsfel står kvar på spelarens rad (main tar bort det). */
#define MU_ERROR_HOLD_S 5
#define MU_ERROR_PREFIX "Kunde inte spela: "

struct mu_app {
	const struct mu_conf *conf;
	struct mu_ui *ui;
	struct mu_ops ops;
	enum mu_view view;
	enum mu_src src;
	struct mu_list sources, albums, tracks;
	char album_title[128];
	int album_scroll; /* listans läge när ett album öppnades, åter vid Tillbaka */
	unsigned gen;     /* hämtningar med annan gen är inaktuella */
	bool loading;
	/* Det spelarens rad visar när inget fel står där. */
	char now_title[256], now_sub[256];
	bool error_shown;
	/* pkspelare står pausad på felet (ljudkortet upptaget) och rapporterar det tills det är
	 * över: det står kvar till dess, inte bara MU_ERROR_HOLD_S. */
	bool error_held;
};

int mu_app_init(struct mu_app *a, const struct mu_conf *conf, struct mu_ui *ui, struct mu_ops ops);
void mu_app_finish(struct mu_app *a);
/* Visa aktuell vy igen (efter mu_ui_layout). */
void mu_app_show(struct mu_app *a);
void mu_app_tap(struct mu_app *a, int x, int y);
/* Svaret på en hämtning; err != NULL = misslyckad (body ignoreras). */
void mu_app_fetched(struct mu_app *a, unsigned gen, const char *body, size_t len, const char *err);
/* Ett tillstånd från pkspelare. */
void mu_app_player(struct mu_app *a, const struct mu_state *s);
void mu_app_time(struct mu_app *a, double pos);
/* pkspelare svarar inte (förbindelsen bröts eller gick inte att få). */
void mu_app_lost(struct mu_app *a);
/* Står ett uppspelningsfel på spelarens rad? Ta bort det (efter MU_ERROR_HOLD_S; inte ett som
 * pkspelare fortfarande rapporterar medan den står pausad). */
bool mu_app_error_shown(const struct mu_app *a);
void mu_app_clear_error(struct mu_app *a);

#endif
