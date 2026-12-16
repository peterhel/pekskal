/*
 * Hemmet i PK_SURF_BG: en textrad överst med det som skrivits och ett rutnät av app-rutor mellan
 * textraden och tangentbordet, med namnet under varje ruta. Så många rutor som ryms; ingen
 * rullning. Tryck på en använd ruta anropar on_app med dess index.
 *
 * Medan en app visas är textraden '< Hem' till vänster (on_app(PK_HOME_HOME)), appens namn i
 * mitten och '×' till höger (on_app(PK_HOME_CLOSE)). Annars har textraden längst till höger ett
 * volymfält (högtalare och procent) när det finns en mixer; tryck på det anropar on_volume.
 */
#ifndef PK_UI_HOME_H
#define PK_UI_HOME_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"
#include "zones.h"

#define PK_HOME_TEXT_MAX 256
#define PK_HOME_TILES_MAX 32
#define PK_HOME_NAME_MAX 48

/* Rutnätet i mm: ruta, namnraden under, minsta mellanrum, kant mot skärm och textrad. */
#define PK_HOME_TILE_MM 16.0
#define PK_HOME_LABEL_MM 5.0
#define PK_HOME_GAP_MM 3.0
#define PK_HOME_MARGIN_MM 3.0
#define PK_HOME_CLOSE_MM 12.0 /* ×-zonens bredd i textraden */
#define PK_HOME_VOL_MM 24.0   /* volymfältets bredd i textraden */
#define PK_HOME_TILE_COLOR 0xf0c040 /* rutans färg när appen inte anger någon */

/* on_app utan ruta: textradens Hem- och ×-zoner medan en app visas. */
#define PK_HOME_HOME (-1)
#define PK_HOME_CLOSE (-2)

/* app = rutans index, PK_HOME_HOME eller PK_HOME_CLOSE. */
typedef void (*pk_home_on_app)(void *data, int app);

struct pk_font;

struct pk_home_tile {
	struct pk_rect r;     /* rutan, skärm = ytans koordinater */
	struct pk_rect label; /* namnet under rutan */
	char name[PK_HOME_NAME_MAX];
	uint32_t color;
	uint32_t *icon; /* r.w x r.h, skalad och blandad mot color; NULL = bokstaven */
	bool used;    /* har en app */
	bool running; /* appen kör: liten markering i hörnet */
	bool busy;    /* appen startar: rutan markerad */
	bool closing; /* appen stängs: rutan grå med × */
};

struct pk_home {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect line;  /* textraden */
	struct pk_rect close; /* ×-zonen längst till höger i textraden */
	struct pk_rect vol;   /* volymfältet längst till höger i textraden */
	struct pk_home_tile tile[PK_HOME_TILES_MAX];
	int ntiles; /* så många som ryms */
	struct pk_zones zones; /* id = rutans index; ruta + namn */
	int text_px, label_px, initial_px;
	char text[PK_HOME_TEXT_MAX];
	int len;
	bool app_shown; /* textraden är '< Hem   namn   ×' */
	char app_name[PK_HOME_NAME_MAX];
	pk_home_on_app on_app;
	void *app_data;
	int vol_pct; /* -1 = inget volymfält */
	bool vol_muted;
	void (*on_volume)(void *data);
	void *vol_data;
};

/* Skapa bakgrundsytan över hela skärmen, lägg ut rutnätet, rita och visa. -1 vid fel. */
int pk_home_init(struct pk_home *h, struct pk_comp *comp, struct pk_font *font,
		 const struct pk_metrics *m);
/* Släpp ikonerna. */
void pk_home_finish(struct pk_home *h);
void pk_home_set_on_app(struct pk_home *h, pk_home_on_app cb, void *data);
/* Ruta i (< ntiles) får en app: namn och färg (0xrrggbb). name NULL = tom ruta. */
void pk_home_set_tile(struct pk_home *h, int i, const char *name, uint32_t color);
/*
 * Ruta i:s ikon: en PNG-sökväg eller ett ikonnamn (icon.h), skalad en gång till rutan. Gäller tills
 * nästa pk_home_set_tile. -1 och en rad på err om den inte går att läsa; rutan behåller bokstaven.
 */
int pk_home_set_tile_icon(struct pk_home *h, int i, const char *icon, FILE *err);
/* Markeringarna på ruta i: appen kör, appen startar, appen stängs. */
void pk_home_set_tile_state(struct pk_home *h, int i, bool running, bool busy, bool closing);
/* Volymfältet: nivå i procent och om det är tyst. pct < 0 tar bort fältet. */
void pk_home_set_volume(struct pk_home *h, int pct, bool muted);
void pk_home_set_on_volume(struct pk_home *h, void (*cb)(void *data), void *data);
/* En app visas (name): textraden blir '< Hem   name   ×'. NULL: texten igen. */
void pk_home_set_app_shown(struct pk_home *h, const char *name);
/* Skriv i textraden: tecken läggs till, "\b" raderar ett tecken, "\n" tömmer raden.
 * Har samma form som pk_kbd_on_key och är tangentbordets standardmottagare. */
void pk_home_type(void *home, const char *utf8, uint32_t keysym);
/* true om trycket träffade en använd ruta, textradens zoner eller volymfältet (DOWN). */
bool pk_home_touch(struct pk_home *h, const struct pk_touch_event *ev);

#endif
