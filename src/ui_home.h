/*
 * Hemmet i PK_SURF_BG: en textrad överst med det som skrivits och en ruta per app (bara en
 * platshållare i version 1). Tryck på rutan anropar on_app.
 */
#ifndef PK_UI_HOME_H
#define PK_UI_HOME_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"
#include "zones.h"

#define PK_HOME_TEXT_MAX 256
#define PK_HOME_APPS 1

/* app = index bland rutorna (0 i version 1). */
typedef void (*pk_home_on_app)(void *data, int app);

struct pk_font;

struct pk_home {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect line;            /* textraden, skärm = ytans koordinater */
	struct pk_rect tile[PK_HOME_APPS];
	struct pk_zones zones;          /* id = appens index */
	int text_px;
	char text[PK_HOME_TEXT_MAX];
	int len;
	pk_home_on_app on_app;
	void *app_data;
};

/* Skapa bakgrundsytan över hela skärmen, rita och visa den. -1 vid fel. */
int pk_home_init(struct pk_home *h, struct pk_comp *comp, struct pk_font *font,
		 const struct pk_metrics *m);
void pk_home_set_on_app(struct pk_home *h, pk_home_on_app cb, void *data);
/* Skriv i textraden: tecken läggs till, "\b" raderar ett tecken, "\n" tömmer raden.
 * Har samma form som pk_kbd_on_key och är tangentbordets standardmottagare. */
void pk_home_type(void *home, const char *utf8, uint32_t keysym);
/* true om trycket träffade en app-ruta (DOWN). */
bool pk_home_touch(struct pk_home *h, const struct pk_touch_event *ev);

#endif
