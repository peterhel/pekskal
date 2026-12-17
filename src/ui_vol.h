/*
 * Volymlisten i PK_SURF_VOL: en stapel över hela bredden strax under textraden, överst över appen
 * och hemmet. Ingen alfa: mörk list, en färgad stapel för nivån och procenten i mitten ('tyst' när
 * det är tyst). Den syns i PK_VOLBAR_SHOW_US efter senaste ändringen; medan den syns ändrar tryck
 * och drag på den volymen, och så länge fingret ligger kvar göms den inte. Ingen klocka här inne:
 * tiderna kommer utifrån.
 */
#ifndef PK_UI_VOL_H
#define PK_UI_VOL_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"

#define PK_VOLBAR_SHOW_US 1500000
#define PK_VOLBAR_H_MM 12.0
#define PK_VOLBAR_PAD_MM 3.0 /* stapelns kant mot listen */

struct pk_font;

struct pk_volbar {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect rect;  /* listen på skärmen */
	struct pk_rect track; /* stapeln, i listens koordinater */
	int text_px;
	int pct;
	bool muted;
	int slot;         /* fingret som drar, -1 = inget */
	uint64_t hide_at; /* göms då, om inget finger ligger kvar */
};

/* Skapa ytan (osynlig) med överkanten på y px. -1 vid fel. */
int pk_volbar_init(struct pk_volbar *b, struct pk_comp *comp, struct pk_font *font,
		   const struct pk_metrics *m, int y);
/* Skärmen vriden: listen i skärmens nya bredd på höjden y; syns den ritas den igen. -1 utan minne. */
int pk_volbar_set_metrics(struct pk_volbar *b, const struct pk_metrics *m, int y);
bool pk_volbar_visible(const struct pk_volbar *b);
/* Rita nivån och visa listen till now_us + PK_VOLBAR_SHOW_US. */
void pk_volbar_show(struct pk_volbar *b, int pct, bool muted, uint64_t now_us);
/* Ny nivå utan att visa listen; syns den ritas den om. */
void pk_volbar_set(struct pk_volbar *b, int pct, bool muted);
/*
 * Ett tryck medan listen syns: true om den tog det (ned på listen och resten av samma finger).
 * *pct = nivån under fingret, -1 om händelsen inte ändrar volymen.
 */
bool pk_volbar_touch(struct pk_volbar *b, const struct pk_touch_event *ev, uint64_t now_us, int *pct);
/* När listen ska gömmas, 0 = inte alls just nu. */
uint64_t pk_volbar_deadline(const struct pk_volbar *b);
void pk_volbar_tick(struct pk_volbar *b, uint64_t now_us);

#endif
