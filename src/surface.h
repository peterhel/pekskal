/*
 * Ytor och komposition. Högst åtta ytor, ritade i ordning bakgrund, app, appens laddare,
 * tangentbord, raden över en liggande app, notisen, volymlist, strömmenyn.
 * Varje yta har en egen CPU-buffert och en rektangel på skärmen. Ingen alfa: den översta
 * synliga ytan vinner. Bara skadade områden kopieras till backbufferten.
 */
#ifndef PK_SURFACE_H
#define PK_SURFACE_H

#include <stdbool.h>

#include "fb.h"

enum pk_surface_id { PK_SURF_BG, PK_SURF_APP, PK_SURF_LOAD, PK_SURF_KBD, PK_SURF_BAR, PK_SURF_NOTE, PK_SURF_VOL, PK_SURF_MENU, PK_SURF_COUNT };

#define PK_DAMAGE_MAX 16

/* Skadelista i skärmkoordinater. Blir den full slås allt ihop till en omslutande rektangel. */
struct pk_damage {
	struct pk_rect r[PK_DAMAGE_MAX];
	int n;
};

struct pk_surface {
	struct pk_fb fb;     /* ytans pixlar; fb.px == NULL betyder ingen buffert */
	struct pk_rect rect; /* var på skärmen, samma storlek som fb (vriden: fb är rect.h x rect.w) */
	bool visible;
	/* Liggande: ytans bild vrids 90° medurs till skärmen, så att ytans överkant ligger längs
	 * rektangelns högra kant (plattan vriden moturs). Ytans (x, y) syns i rektangelns
	 * (rect.w - 1 - y, x). */
	bool rot;
};

struct pk_comp {
	int w, h; /* skärmens storlek */
	uint32_t clear; /* färg där ingen synlig yta finns */
	struct pk_surface surf[PK_SURF_COUNT];
	struct pk_damage cur;  /* skadat sedan senaste paint */
	struct pk_damage prev; /* det som målades förra gången, saknas i den andra buffern */
	unsigned seq; /* räknas upp vid varje ny skada; ändrad = något kommer att synas */
	bool lock;    /* mlock på nya ytbilder (skalet har låst sitt minne) */
};

void pk_damage_add(struct pk_damage *d, struct pk_rect r);

void pk_comp_init(struct pk_comp *c, int w, int h);
void pk_comp_finish(struct pk_comp *c);

/* Släpp ytans buffert (den syns inte längre). */
void pk_surface_free(struct pk_comp *c, enum pk_surface_id id);
/* Skapa (eller ersätt) ytans buffert, w x h på skärmposition (x, y). Osynlig från början. -1 vid fel. */
int pk_surface_alloc(struct pk_comp *c, enum pk_surface_id id, int x, int y, int w, int h);
/* Samma, liggande om rot: (x, y, w, h) är rektangeln på skärmen och bufferten blir h x w. */
int pk_surface_alloc_rot(struct pk_comp *c, enum pk_surface_id id, int x, int y, int w, int h, bool rot);
/* Skärmpunkten (x, y) i ytans koordinater (vriden tillbaka om ytan är liggande). */
void pk_surface_from_screen(const struct pk_surface *s, int x, int y, int *sx, int *sy);
/* Tvärtom: punkten (sx, sy) i ytans koordinater på skärmen. */
void pk_surface_to_screen(const struct pk_surface *s, int sx, int sy, int *x, int *y);
/* Ytans buffert att rita i. Säg till med pk_surface_damage efteråt. */
struct pk_fb *pk_surface_fb(struct pk_comp *c, enum pk_surface_id id);
/* Markera r (i ytans koordinater) som ändrad. */
void pk_surface_damage(struct pk_comp *c, enum pk_surface_id id, struct pk_rect r);
void pk_surface_set_visible(struct pk_comp *c, enum pk_surface_id id, bool visible);
/* Skada hela skärmen, t.ex. efter modeset. */
void pk_comp_damage_all(struct pk_comp *c);

bool pk_comp_has_damage(const struct pk_comp *c);
/*
 * Komponera skadade områden in i dst. dst ska vara den buffert som ska visas härnäst; den har
 * missat förra bildens ändringar (dubbelbuffring), så de målas också. Tömmer skadelistan.
 */
void pk_comp_paint(struct pk_comp *c, struct pk_fb *dst);
/* Hela skärmen som den ser ut med ytorna nu, i dst (w x h), utan att röra skadelistan. */
void pk_comp_compose(const struct pk_comp *c, struct pk_fb *dst);

#endif
