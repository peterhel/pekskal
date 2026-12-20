/*
 * Ytor och komposition. Högst tio ytor, ritade i ordning bakgrund, app, appens laddare,
 * tangentbord, raden över en liggande app, notisen, notiserna överst (ui_toast.h), volymlist,
 * wifimenyn, strömmenyn.
 * Varje yta har en egen CPU-buffert och en rektangel på skärmen. Ingen alfa: den översta
 * synliga ytan vinner. Bara skadade områden kopieras till backbufferten.
 *
 * Skärmen kan vara vriden (pk_comp_set_rot): ytor, skador och pek är då i den vridna skärmens
 * koordinater (w x h, liggande 1280x800 på plattan), och bilden vrids till panelen (pw x ph) först
 * vid kopian till backbufferten. Bara den kopian, skärmdumpen och pekskärmens punkter
 * (pk_comp_from_phys) ser panelens koordinater.
 */
#ifndef PK_SURFACE_H
#define PK_SURFACE_H

#include <stdbool.h>

#include "fb.h"

enum pk_surface_id { PK_SURF_BG, PK_SURF_APP, PK_SURF_LOAD, PK_SURF_KBD, PK_SURF_BAR, PK_SURF_NOTE, PK_SURF_TOAST, PK_SURF_VOL, PK_SURF_WIFI, PK_SURF_MENU, PK_SURF_COUNT };

#define PK_DAMAGE_MAX 16

/* Skadelista i skärmkoordinater. Blir den full slås allt ihop till en omslutande rektangel. */
struct pk_damage {
	struct pk_rect r[PK_DAMAGE_MAX];
	int n;
};

struct pk_surface {
	struct pk_fb fb;     /* ytans pixlar; fb.px == NULL betyder ingen buffert */
	struct pk_rect rect; /* var på skärmen, samma storlek som fb */
	bool visible;
	const struct pk_fb *src; /* NULL = fb; annars bilden som visas i stället (pk_surface_set_src) */
	void (*access)(void *data, bool start); /* runt läsningen av src, NULL = ingen */
	void *access_data;
};

struct pk_comp {
	int w, h;   /* skärmens storlek, vriden */
	int pw, ph; /* panelens */
	/* Kvartsvarv medurs som bilden vrids till panelen: 0 stående, 1 skärmens överkant längs
	 * panelens högra kant (plattan hålls vriden moturs), 2 upp och ned, 3 överkanten längs
	 * panelens vänstra kant. Skärmens (x, y) syns på panelen i 1: (pw - 1 - y, x),
	 * 2: (pw - 1 - x, ph - 1 - y), 3: (y, ph - 1 - x). */
	int rot;
	uint32_t clear; /* färg där ingen synlig yta finns */
	struct pk_surface surf[PK_SURF_COUNT];
	struct pk_damage cur;  /* skadat sedan senaste paint */
	struct pk_damage prev; /* det som målades förra gången, saknas i den andra buffern */
	unsigned seq; /* räknas upp vid varje ny skada; ändrad = något kommer att synas */
	bool lock;    /* mlock på nya ytbilder (skalet har låst sitt minne) */
};

void pk_damage_add(struct pk_damage *d, struct pk_rect r);

/* w x h är panelens storlek; ingen vridning. */
void pk_comp_init(struct pk_comp *c, int w, int h);
/* Vrid skärmen q kvartsvarv (0..3): w och h byts för udda q, och allt skadas. Ytorna står kvar som
 * de är; deras ägare lägger ut dem igen för den nya storleken. */
void pk_comp_set_rot(struct pk_comp *c, int q);
/* Skärmens punkt (x, y) på panelen, och tillbaka. */
void pk_comp_to_phys(const struct pk_comp *c, int x, int y, int *px, int *py);
void pk_comp_from_phys(const struct pk_comp *c, int px, int py, int *x, int *y);
/* Skärmens rektangel r på panelen. */
struct pk_rect pk_comp_rect_to_phys(const struct pk_comp *c, struct pk_rect r);
void pk_comp_finish(struct pk_comp *c);

/* Släpp ytans buffert (den syns inte längre). */
void pk_surface_free(struct pk_comp *c, enum pk_surface_id id);
/* Skapa (eller ersätt) ytans buffert, w x h på skärmposition (x, y). Osynlig från början. -1 vid fel. */
int pk_surface_alloc(struct pk_comp *c, enum pk_surface_id id, int x, int y, int w, int h);
/* Skärmpunkten (x, y) i ytans koordinater. */
void pk_surface_from_screen(const struct pk_surface *s, int x, int y, int *sx, int *sy);
/* Tvärtom: punkten (sx, sy) i ytans koordinater på skärmen. */
void pk_surface_to_screen(const struct pk_surface *s, int sx, int sy, int *x, int *y);
/* Ytans buffert att rita i. Säg till med pk_surface_damage efteråt. */
struct pk_fb *pk_surface_fb(struct pk_comp *c, enum pk_surface_id id);
/*
 * Visa src i stället för ytans egen buffert (NULL = den egna igen), utan kopia: src ska vara lika
 * stor som ytan och leva så länge den är satt. access (om inte NULL) anropas med start = true före
 * och false efter varje målning som läser src. Ingenting skadas; säg till med pk_surface_damage.
 * pk_surface_alloc och pk_surface_free tar bort den.
 */
void pk_surface_set_src(struct pk_comp *c, enum pk_surface_id id, const struct pk_fb *src,
			void (*access)(void *data, bool start), void *access_data);
/* Markera r (i ytans koordinater) som ändrad. */
void pk_surface_damage(struct pk_comp *c, enum pk_surface_id id, struct pk_rect r);
void pk_surface_set_visible(struct pk_comp *c, enum pk_surface_id id, bool visible);
/* Skada hela skärmen, t.ex. efter modeset. */
void pk_comp_damage_all(struct pk_comp *c);

bool pk_comp_has_damage(const struct pk_comp *c);
/*
 * Komponera skadade områden in i dst (panelens storlek, vridet). dst ska vara den buffert som ska visas härnäst; den har
 * missat förra bildens ändringar (dubbelbuffring), så de målas också. Tömmer skadelistan.
 */
void pk_comp_paint(struct pk_comp *c, struct pk_fb *dst);
/* Hela skärmen som den ser ut med ytorna nu, i dst (panelens pw x ph), utan att röra skadelistan. */
void pk_comp_compose(const struct pk_comp *c, struct pk_fb *dst);

#endif
