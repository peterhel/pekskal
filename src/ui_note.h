/*
 * En kort notis i PK_SURF_NOTE: en mörkröd list över hela bredden strax under textraden (där
 * volymlisten också ligger; volymlisten ligger över den), med en rad vit text i mitten. Den syns i
 * PK_NOTE_SHOW_US; ett tryck på den gömmer den direkt (och resten av samma finger är notisens).
 * Ingen klocka här inne: tiderna kommer utifrån.
 */
#ifndef PK_UI_NOTE_H
#define PK_UI_NOTE_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"

#define PK_NOTE_SHOW_US 6000000
#define PK_NOTE_H_MM 12.0
#define PK_NOTE_TEXT_MAX 96

struct pk_font;

struct pk_note {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_rect rect; /* listen på skärmen */
	int text_px;
	int slot;         /* fingret som gömde den, -1 = inget */
	uint64_t hide_at; /* 0 = gömd */
	char text[PK_NOTE_TEXT_MAX]; /* det som visas, för att rita om det när skärmen vrids */
};

/* Skapa ytan (osynlig) med överkanten på y px. -1 vid fel. */
int pk_note_init(struct pk_note *n, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m, int y);
/* Skärmen vriden: listen i skärmens nya bredd på höjden y; syns den ritas den igen. -1 utan minne. */
int pk_note_set_metrics(struct pk_note *n, const struct pk_metrics *m, int y);
bool pk_note_visible(const struct pk_note *n);
/* Rita text och visa notisen till now_us + PK_NOTE_SHOW_US. */
void pk_note_show(struct pk_note *n, const char *text, uint64_t now_us);
/* true om notisen tog händelsen: DOWN på den synliga listen (den göms), och samma fingers MOTION och UP. */
bool pk_note_touch(struct pk_note *n, const struct pk_touch_event *ev);
/* När notisen ska gömmas, 0 = den syns inte. */
uint64_t pk_note_deadline(const struct pk_note *n);
void pk_note_tick(struct pk_note *n, uint64_t now_us);

#endif
