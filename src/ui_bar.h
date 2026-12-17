/*
 * Raden över en app (PK_SURF_BAR): '< Hem  Esc  Meny  namn  ×' i en egen yta. Över en liggande
 * app ligger den längs skärmens högra långsida, vriden som appen, så att den ligger överst när
 * plattan hålls liggande (vriden moturs); över en stående app ligger den överst. Den visas på begäran (Windows-knappen) och göms efter
 * PK_BAR_SHOW_US; ett tryck på Esc eller Meny räknar om tiden. Klockan kommer utifrån, så testerna
 * kör med falsk klocka; main väcks vid pk_bar_deadline.
 */
#ifndef PK_UI_BAR_H
#define PK_UI_BAR_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"
#include "zones.h"

#define PK_BAR_H_MM 12.0 /* som hemmets textrad */
#define PK_BAR_SHOW_US 4000000
#define PK_BAR_NAME_MAX 48

enum pk_bar_action { PK_BAR_NONE, PK_BAR_HOME, PK_BAR_ESC, PK_BAR_MENU, PK_BAR_CLOSE };

struct pk_font;

struct pk_bar {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics port; /* skärmen, stående */
	struct pk_metrics m;   /* radens: liggande med bredd och höjd bytta */
	struct pk_zones zones; /* id = enum pk_bar_action, i radens (liggande) koordinater */
	struct pk_rect home, esc, menu, close, name; /* radens koordinater */
	int text_px;
	char app_name[PK_BAR_NAME_MAX];
	uint64_t hide_at;            /* 0 = gömd */
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned på raden: MOTION och UP är radens */
};

/* Ytan längs högra långsidan av skärmen m (stående), gömd. -1 vid fel. */
int pk_bar_init(struct pk_bar *b, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m);
/* Visa raden med appens namn i PK_BAR_SHOW_US från now_us, liggande eller överst (stående).
 * Byter den läge får ytan en ny buffert; -1 utan minne (raden syns inte). */
int pk_bar_show(struct pk_bar *b, const char *name, bool landscape, uint64_t now_us);
void pk_bar_hide(struct pk_bar *b);
bool pk_bar_visible(const struct pk_bar *b);
/* Klockan har gått: göm raden om tiden är ute. */
void pk_bar_tick(struct pk_bar *b, uint64_t now_us);
/* När pk_bar_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_bar_deadline(const struct pk_bar *b);
/*
 * En pekhändelse (skärmkoordinater). true = raden tar den: DOWN på den synliga raden (*act blir
 * zonen som träffades, eller PK_BAR_NONE), och MOTION/UP för ett finger som gick ned där.
 * Esc och Meny räknar om tiden från ev->t_us.
 */
bool pk_bar_touch(struct pk_bar *b, const struct pk_touch_event *ev, enum pk_bar_action *act);

#endif
