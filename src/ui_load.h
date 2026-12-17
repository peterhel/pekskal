/*
 * Laddaren medan en app startar, i PK_SURF_LOAD: i appens läge, stående från appytans överkant
 * till skärmens nederkant (textraden ovanför är '< Hem  namn  ×'), eller liggande över hela
 * skärmen, vriden som appen. Mot hemmets bakgrund, uppifrån och ned: appens ikon (eller
 * bokstaven i rutans färg), namnet, en ring av PK_LOAD_DOTS punkter runt pk-loggan där en
 * ljus punkt går runt, och nederst ett diskret 'pekskal'.
 *
 * Ringen tar ett steg var PK_LOAD_STEP_US: bara de två punkter som ändras ritas och skadas.
 * Startar appen inte (pk_load_fail) står 'Kunde inte starta namn' i stället för namnet och
 * ringen, och inget rör sig. Bufferten finns bara medan laddaren syns. Klockan kommer utifrån.
 */
#ifndef PK_UI_LOAD_H
#define PK_UI_LOAD_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"

#define PK_LOAD_STEP_US 125000 /* 8 bilder/s */
#define PK_LOAD_DOTS 8
#define PK_LOAD_FAIL_TEXT "Kunde inte starta"

struct pk_font;

struct pk_load {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect port, land; /* skärmrektanglarna, stående och liggande */
	bool failed;
	int phase; /* den ljusa punkten */
	uint64_t next_at;
	/* Ytans koordinater: punkterna, och raden med namnet och ringen (felet ritas där). */
	struct pk_rect dot[PK_LOAD_DOTS], name_r, ring_r;
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned på laddaren */
};

/* port: stående yta (skärm), land: liggande. Ingen buffert ännu. */
void pk_load_init(struct pk_load *l, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m,
		  struct pk_rect port, struct pk_rect land);
/*
 * Rita och visa laddaren för appen name: ikonen icon (iw x ih, NULL = bokstaven på color),
 * liggande om landscape. Ringen tar sitt första steg vid now_us + PK_LOAD_STEP_US. -1 utan minne.
 */
int pk_load_show(struct pk_load *l, const char *name, uint32_t color, const uint32_t *icon, int iw, int ih,
		 bool landscape, uint64_t now_us);
/* 'Kunde inte starta name' i stället för namnet och ringen; ringen står still. */
void pk_load_fail(struct pk_load *l, const char *name);
/* Göm laddaren och släpp bufferten. */
void pk_load_hide(struct pk_load *l);
bool pk_load_visible(const struct pk_load *l);
/* När ringen ska ta nästa steg, 0 = aldrig (gömd eller felet visas). */
uint64_t pk_load_deadline(const struct pk_load *l);
void pk_load_tick(struct pk_load *l, uint64_t now_us);
/* true om laddaren tar händelsen: DOWN på den synliga ytan, och samma fingers MOTION och UP. */
bool pk_load_touch(struct pk_load *l, const struct pk_touch_event *ev);

#endif
