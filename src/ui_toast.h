/*
 * Notiser överst (toasts) i PK_SURF_TOAST: högst PK_TOAST_MAX lister över hela bredden från
 * skärmens överkant, den nyaste överst. Varje list har appens ikon (rutans, nedskalad; utan ikon
 * rutans färg och första bokstaven), rubriken i fetstil och en rad text under; det som inte ryms
 * slutar med '…'. En list syns i PK_TOAST_SHOW_US; kommer en fjärde går den äldsta.
 *
 * Ett tryck (DOWN och UP utan att fingret rört sig PK_TOAST_MOVE_MM) anropar on_tap med appens
 * index och tar bort listen; ett svep uppåt på PK_TOAST_SWIPE_MM tar bort den. Hela fingret är
 * notisens från DOWN på en list.
 *
 * Medan skärmen är av (pk_toast_set_asleep) syns inget: det som syntes när den släcktes tas bort,
 * och det som kommer sparas och visas när skärmen tänds (var och en i PK_TOAST_SHOW_US från då).
 * Ingen klocka här inne: tiderna kommer utifrån.
 */
#ifndef PK_UI_TOAST_H
#define PK_UI_TOAST_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"

#define PK_TOAST_MAX 3
#define PK_TOAST_SHOW_US 4000000
#define PK_TOAST_H_MM 14.0
#define PK_TOAST_MOVE_MM 3.0
#define PK_TOAST_SWIPE_MM 5.0
#define PK_TOAST_TITLE_MAX 128
#define PK_TOAST_TEXT_MAX 384

struct pk_font;

struct pk_toast_item {
	int app;          /* appens index (rutan) */
	char title[PK_TOAST_TITLE_MAX];
	char text[PK_TOAST_TEXT_MAX];
	char initial[8];  /* första bokstaven i namnet, när ikon saknas */
	uint32_t color;   /* rutans färg */
	uint32_t *icon;   /* icon_px x icon_px, NULL = färgen och bokstaven */
	uint64_t hide_at; /* 0 = väntar på att skärmen tänds */
};

struct pk_toast {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_rect rect; /* listerna på skärmen, n * item_h hög */
	int w;               /* skärmens bredd */
	int item_h, pad, icon_px, title_px, text_px, move_px, swipe_px; /* px, satta i pk_toast_init */
	struct pk_toast_item item[PK_TOAST_MAX]; /* nyast först */
	int n;
	bool asleep;
	/* Fingret på en list: slot (-1 = inget), listen (-1 = borttagen under fingret), var det gick
	 * ned och om det rört sig. */
	int slot, slot_item, x0, y0;
	bool moved;
	void (*on_tap)(void *data, int app);
	void *tap_data;
};

/* Mått ur m (de står kvar när skärmen vrids); ingen yta förrän något visas. */
void pk_toast_init(struct pk_toast *t, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m);
/* Släpp ikonerna och ytan. */
void pk_toast_finish(struct pk_toast *t);
void pk_toast_set_on_tap(struct pk_toast *t, void (*cb)(void *data, int app), void *data);
/* Skärmen vriden: listerna i den nya bredden (m->w_px). -1 utan minne (de göms då). */
int pk_toast_set_metrics(struct pk_toast *t, const struct pk_metrics *m);
/*
 * En ny notis för app (index), med appens namn (första bokstaven), rutans färg och ikon (iw x ih,
 * NULL = ingen), rubrik och text. Överst; den äldsta går om det redan finns PK_TOAST_MAX.
 * 0 = visas, 1 = väntar (skärmen av), -1 utan minne.
 */
int pk_toast_push(struct pk_toast *t, int app, const char *name, uint32_t color, const uint32_t *icon, int iw,
		  int ih, const char *title, const char *text, uint64_t now_us);
/* Skärmen släcks (det som syns tas bort) eller tänds (det som väntar visas). */
void pk_toast_set_asleep(struct pk_toast *t, bool asleep, uint64_t now_us);
bool pk_toast_visible(const struct pk_toast *t);
/* true om notisen tog händelsen: DOWN på en synlig list, och samma fingers MOTION och UP. */
bool pk_toast_touch(struct pk_toast *t, const struct pk_touch_event *ev);
/* Nästa gång en list ska bort, 0 = ingen. */
uint64_t pk_toast_deadline(const struct pk_toast *t);
void pk_toast_tick(struct pk_toast *t, uint64_t now_us);

#endif
