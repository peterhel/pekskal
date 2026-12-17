/*
 * Gränssnittet: font, hem och tangentbord ihop, och vem som får en pekhändelse. main gör
 * pk_ui_init och skickar varje pekhändelse till pk_ui_touch; det som ritas skadar ytorna och
 * syns efter nästa pk_comp_paint i samma varv i loopen.
 *
 * Steg 3 kopplar in sig med:
 *   pk_kbd_set_on_key(&ui->kbd, cb, data)    tangenttryck till klienten i stället för hemmet
 *   pk_home_set_on_app(&ui->home, cb, data)  tryck på appens ruta
 *   pk_ui_app_area(ui)                       var app-ytan ska ligga (överst, ned till tangentbordet)
 * och tar själv de tryck som pk_ui_touch lämnar (returnerar false).
 */
#ifndef PK_UI_SHELL_H
#define PK_UI_SHELL_H

#include <stdbool.h>

#include "kbd.h"
#include "timelog.h"
#include "ui_home.h"

#define PK_DEFAULT_FONT "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf"

struct pk_ui {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_home home;
	struct pk_kbd kbd;
	struct pk_metrics m0;   /* panelens mått, ovriden; de nuvarande är home.m */
	struct pk_timelog *log; /* NULL = ingen loggning; sätts efter pk_ui_init */
};

/* Öppna fonten, skapa hemmet (PK_SURF_BG) och tangentbordet (PK_SURF_KBD). -1 vid fel. */
int pk_ui_init(struct pk_ui *ui, struct pk_comp *comp, const struct pk_metrics *m,
	       const char *font_path);
void pk_ui_finish(struct pk_ui *ui);
/* Vrid skärmen q kvartsvarv (pk_comp_set_rot) och lägg ut hemmet och tangentbordet igen för den.
 * Ingenting om den redan är vriden så. -1 utan minne. */
int pk_ui_rotate(struct pk_ui *ui, int q);
/*
 * Tangentbordet först (det ligger överst), sedan hemmet om inte en synlig app-yta täcker punkten.
 * false = ingen tog trycket; det är appens (steg 3) eller ingens.
 * Ett DOWN loggas i log bara om det skadade någon yta under anropet (även via on_key/on_app);
 * ett tryck som inte ritar något skulle annars få tiden från en senare ritning.
 */
bool pk_ui_touch(struct pk_ui *ui, const struct pk_touch_event *ev);
/* Skärmrektangeln från skärmens överkant till tangentbordet: en app täcker textraden. */
struct pk_rect pk_ui_app_area(const struct pk_ui *ui);

#endif
