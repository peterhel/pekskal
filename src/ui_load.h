/*
 * Laddaren medan en app startar, i PK_SURF_LOAD, i den rektangel appen ger (wl_app.h: under
 * textraden '< Hem  namn  ×', eller över hela skärmen för en liggande app). Mot hemmets
 * bakgrund, uppifrån och ned: appens ikon (eller bokstaven i rutans färg), namnet, en ring av PK_LOAD_DOTS punkter runt pk-loggan där en
 * ljus punkt går runt, och nederst ett diskret 'pekskal'.
 *
 * Ringen tar ett steg var PK_LOAD_STEP_US: bara de två punkter som ändras ritas och skadas.
 * Startar appen inte (pk_load_fail) står 'Kunde inte starta namn' i stället för namnet och
 * ringen (eller en annan text, pk_load_fail_text), och inget rör sig. Bufferten finns bara medan
 * laddaren syns. Klockan kommer utifrån.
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
	bool failed;
	char fail[128]; /* texten som står i stället för namnet och ringen medan failed */
	/* Det som visas, för att rita om det när skärmen vrids: namnet, färgen och ikonen (ägs av
	 * hemmets ruta). */
	char name[64];
	uint32_t color;
	const uint32_t *icon;
	int iw, ih;
	int phase; /* den ljusa punkten */
	uint64_t next_at;
	/* Ytans koordinater: punkterna, och raden med namnet och ringen (felet ritas där). */
	struct pk_rect dot[PK_LOAD_DOTS], name_r, ring_r;
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned på laddaren */
};

/* Ingen buffert ännu. */
void pk_load_init(struct pk_load *l, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m);
/*
 * Rita och visa laddaren för appen name i skärmrektangeln r: ikonen icon (iw x ih, NULL =
 * bokstaven på color; ska leva medan laddaren syns). Ringen tar sitt första steg vid
 * now_us + PK_LOAD_STEP_US. -1 utan minne.
 */
int pk_load_show(struct pk_load *l, const char *name, uint32_t color, const uint32_t *icon, int iw, int ih,
		 struct pk_rect r, uint64_t now_us);
/* Skärmen vriden: syns laddaren ritas den igen i r med de nya måtten, i samma tillstånd (ringens
 * punkt, felet). -1 utan minne (då är den gömd). */
int pk_load_move(struct pk_load *l, const struct pk_metrics *m, struct pk_rect r);
/* 'Kunde inte starta name' i stället för namnet och ringen; ringen står still. */
void pk_load_fail(struct pk_load *l, const char *name);
/* Som pk_load_fail, med en egen text (wl_app.h: 'namn svarar inte'). */
void pk_load_fail_text(struct pk_load *l, const char *text);
/* Göm laddaren och släpp bufferten. */
void pk_load_hide(struct pk_load *l);
bool pk_load_visible(const struct pk_load *l);
/* När ringen ska ta nästa steg, 0 = aldrig (gömd eller felet visas). */
uint64_t pk_load_deadline(const struct pk_load *l);
void pk_load_tick(struct pk_load *l, uint64_t now_us);
/* true om laddaren tar händelsen: DOWN på den synliga ytan, och samma fingers MOTION och UP. */
bool pk_load_touch(struct pk_load *l, const struct pk_touch_event *ev);

#endif
