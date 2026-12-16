/*
 * Appens logik: vilka vyer som finns (källor → album → spår, källor → radio), vad ett tryck gör,
 * och vad spelaren visar. Nät och uppspelning går via mu_ops, så att allt detta kan köras i
 * värdtesterna utan Wayland, curl eller mpv.
 */
#ifndef MU_APP_H
#define MU_APP_H

#include <stdbool.h>
#include <stddef.h>

#include "conf.h"
#include "list.h"
#include "ui.h"

struct mu_ops {
	void *data;
	/* Hämta url med huvudet hdr; svaret till mu_app_fetched med samma gen. */
	void (*fetch)(void *data, unsigned gen, const char *url, const char *hdr);
	/* Avbryt pågående hämtningar; deras svar kommer aldrig. */
	void (*cancel)(void *data);
	/* Ersätt spellistan med urls och börja spela urls[start]. -1 om inget kan spelas. */
	int (*play)(void *data, char *const *urls, int n, int start);
	void (*toggle)(void *data);
	void (*prev)(void *data);
	void (*next)(void *data);
	void (*seek)(void *data, double frac);
};

/* Spelarens rad när uppspelningen inte kunde starta. */
#define MU_CANT_PLAY "Kan inte spela"

enum mu_view { MU_V_SOURCES, MU_V_ALBUMS, MU_V_TRACKS };
enum mu_src { MU_SRC_JELLYFIN, MU_SRC_LOCAL, MU_SRC_RADIO };

/* Det spelaren (mpv) rapporterar. */
struct mu_now {
	int pos; /* index i spellistan, -1 = inget */
	bool idle, paused;
	double dur;
	const char *media_title; /* NULL om okänd; för radio är det låtens namn ur strömmen */
	const char *artist;
	/* Ett spår kunde inte spelas (mpv:s END_FILE med fel): felet som text och spårets index.
	 * Bara i den rapport där det hände, annars NULL. */
	const char *error;
	int error_pos;
};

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
	struct mu_list queue; /* det som spelas: rubriker, underrader */
	bool queue_radio;
	int qpos;
	/* Det spelarens rad visar när inget fel står där. */
	char now_title[256], now_sub[256];
	bool error_shown;
};

int mu_app_init(struct mu_app *a, const struct mu_conf *conf, struct mu_ui *ui, struct mu_ops ops);
void mu_app_finish(struct mu_app *a);
/* Visa aktuell vy igen (efter mu_ui_layout). */
void mu_app_show(struct mu_app *a);
void mu_app_tap(struct mu_app *a, int x, int y);
/* Svaret på en hämtning; err != NULL = misslyckad (body ignoreras). */
void mu_app_fetched(struct mu_app *a, unsigned gen, const char *body, size_t len, const char *err);
void mu_app_player(struct mu_app *a, const struct mu_now *now);
void mu_app_time(struct mu_app *a, double pos);
/* Står ett uppspelningsfel på spelarens rad? Ta bort det (efter MU_ERROR_HOLD_S). */
bool mu_app_error_shown(const struct mu_app *a);
void mu_app_clear_error(struct mu_app *a);

#endif
