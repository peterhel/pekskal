/*
 * Raden över en app (PK_SURF_BAR): '< Hem  Esc  Meny  Tgb  namn  ×' i en egen yta, överst på skärmen i
 * dess vridning (surface.h), med bredare knappar när skärmen ligger. Den visas på begäran (Windows-knappen) och göms efter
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

enum pk_bar_action { PK_BAR_NONE, PK_BAR_HOME, PK_BAR_ESC, PK_BAR_MENU, PK_BAR_KBD, PK_BAR_CLOSE };

struct pk_font;

struct pk_bar {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;   /* skärmens, i dess vridning */
	struct pk_zones zones; /* id = enum pk_bar_action, i radens koordinater */
	struct pk_rect home, esc, menu, kbd, close, name; /* radens koordinater */
	int text_px;
	char app_name[PK_BAR_NAME_MAX];
	uint64_t hide_at;            /* 0 = gömd */
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned på raden: MOTION och UP är radens */
};

/* Ytan överst på skärmen m, gömd. -1 vid fel. */
int pk_bar_init(struct pk_bar *b, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m);
/* Skärmen vriden: ytan läggs ut för de nya måtten; syns raden ritas den igen. -1 utan minne. */
int pk_bar_set_metrics(struct pk_bar *b, const struct pk_metrics *m);
/* Visa raden med appens namn i PK_BAR_SHOW_US från now_us. -1 om ytan saknas (inget minne). */
int pk_bar_show(struct pk_bar *b, const char *name, uint64_t now_us);
void pk_bar_hide(struct pk_bar *b);
bool pk_bar_visible(const struct pk_bar *b);
/* Klockan har gått: göm raden om tiden är ute. */
void pk_bar_tick(struct pk_bar *b, uint64_t now_us);
/* När pk_bar_tick ska köras härnäst, 0 = aldrig. */
uint64_t pk_bar_deadline(const struct pk_bar *b);
/*
 * En pekhändelse (skärmkoordinater). true = raden tar den: DOWN på den synliga raden (*act blir
 * zonen som träffades, eller PK_BAR_NONE), och MOTION/UP för ett finger som gick ned där.
 * Esc, Meny och Tgb räknar om tiden från ev->t_us.
 */
bool pk_bar_touch(struct pk_bar *b, const struct pk_touch_event *ev, enum pk_bar_action *act);

#endif
