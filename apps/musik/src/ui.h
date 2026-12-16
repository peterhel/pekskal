/*
 * Appens yta, uppifrån: rubrikrad (Tillbaka + rubrik), listan, och spelaren längst ned som alltid
 * syns: tidslinjen (tryck = hoppa dit), titel/artist, föregående / spela-paus / nästa.
 * Allt mäts i mm (pk_metrics ur wl_output) och ritas i en CPU-buffert. Varje ändring lägger sin
 * del av ytan i damage; mu_ui_render ritar bara de delar som skadats.
 */
#ifndef MU_UI_H
#define MU_UI_H

#include <stdbool.h>

#include "fb.h"
#include "font.h"
#include "list.h"
#include "mm.h"
#include "zones.h"

#define MU_HEADER_MM 11.0
#define MU_ROW_MM 11.0
#define MU_SEEK_MM 9.0
#define MU_INFO_MM 10.0
#define MU_CTRL_MM 13.0
#define MU_BACK_W_MM 20.0
#define MU_PAD_MM 3.0
/* Rubrik + två rader + spelaren; mindre yta än så går inte att använda. */
#define MU_MIN_H_MM (MU_HEADER_MM + 2 * MU_ROW_MM + MU_SEEK_MM + MU_INFO_MM + MU_CTRL_MM)
#define MU_MIN_W_MM 40.0

enum mu_hit { MU_HIT_NONE, MU_HIT_BACK, MU_HIT_ROW, MU_HIT_PREV, MU_HIT_PLAY, MU_HIT_NEXT, MU_HIT_SEEK };

struct mu_ui {
	struct pk_metrics m; /* skärmens px och mm: ger px/mm */
	struct pk_font *font;
	int w, h;
	int text_px, sub_px, head_px;
	int row_h;
	struct pk_rect header, list, player, seek, info, ctrl;
	struct pk_zones zones; /* ytans koordinater, id = enum mu_hit */

	char title[128];
	bool back;
	const struct mu_list *items; /* ägs av den som anropar mu_ui_set_list */
	char status[192];            /* visas när listan är tom; \n delar rader */
	int scroll;                  /* px */

	char now_title[256], now_sub[256];
	bool active, paused; /* active = något är laddat */
	double pos, dur;     /* s; dur <= 0 = okänd (radio) */

	struct pk_rect damage;
};

/* Räkna ut ytan för w x h px. -1 om den är mindre än MU_MIN_*_MM. Skadar hela ytan. */
int mu_ui_layout(struct mu_ui *ui, const struct pk_metrics *m, struct pk_font *font, int w, int h);
double mu_ui_px_per_mm(const struct mu_ui *ui);
void mu_ui_damage(struct mu_ui *ui, struct pk_rect r);

/* Ny lista: rullningen börjar på scroll (klampas). */
void mu_ui_set_list(struct mu_ui *ui, const char *title, bool back, const struct mu_list *items,
		    const char *status, int scroll);
void mu_ui_set_status(struct mu_ui *ui, const char *status);
/* Rulla listan dy px (fingret nedåt = positivt = mot början). */
void mu_ui_scroll(struct mu_ui *ui, double dy);
void mu_ui_set_now(struct mu_ui *ui, const char *title, const char *sub);
void mu_ui_set_state(struct mu_ui *ui, bool active, bool paused, double dur);
/* Skadar tidslinjen bara om den visade sekunden eller stapeln ändras. */
void mu_ui_set_pos(struct mu_ui *ui, double pos);

/* Rita det skadade i fb (w x h). damage lämnas kvar; den som skickar ytan nollställer den. */
void mu_ui_render(struct mu_ui *ui, struct pk_fb *fb);

/* Vad (x, y) träffar. row = listans rad, frac = andel av tidslinjen (0..1). */
enum mu_hit mu_ui_hit(const struct mu_ui *ui, int x, int y, int *row, double *frac);

#endif
