/*
 * pktelefons yta, tre vyer efter samtalets tillstånd (phone.h):
 *
 *   knappsats  statusrad, nummerfält med Radera, 3x4 siffror, Ring (grön)
 *   samtal     statusrad, nummer och tid, Mikrofon av / Knappsats / Volym − / Volym +, Lägg på
 *              (röd); med knappsatsen öppen DTMF-siffror i stället för knapparna, och Dölj
 *   inkommande hela ytan: nummer och namn, Avvisa (röd) och Svara (grön)
 *
 * Allt mäts i mm (pk_metrics ur wl_output) och ritas i en CPU-buffert, med skalets fb och font.
 * Hela ytan ritas om när vyn eller något i den ändras; tiden under ett samtal skadar bara sin rad.
 */
#ifndef PT_UI_H
#define PT_UI_H

#include <stdbool.h>

#include "fb.h"
#include "font.h"
#include "mm.h"
#include "phone.h"
#include "zones.h"

#define PT_STATUS_MM 8.0
#define PT_NUMBER_MM 16.0
#define PT_KEY_MIN_MM 10.0
#define PT_KEY_MAX_MM 18.0
#define PT_BIG_MM 16.0 /* Ring, Lägg på */
#define PT_PEER_MM 24.0
#define PT_PAD_MM 3.0
#define PT_DTMF_ROW_MM 12.0 /* de skickade DTMF-tecknen */
#define PT_MIN_W_MM 45.0
/* Den högsta vyn (DTMF) med de minsta tangenterna. */
#define PT_MIN_H_MM (PT_STATUS_MM + PT_NUMBER_MM + PT_DTMF_ROW_MM + 4 * PT_KEY_MIN_MM + PT_BIG_MM)

enum pt_hit {
	PT_HIT_NONE,
	PT_HIT_KEY, /* *key = tecknet */
	PT_HIT_DEL,
	PT_HIT_CALL,
	PT_HIT_HANGUP,
	PT_HIT_MUTE,
	PT_HIT_PAD, /* knappsatsen under samtalet: öppna/dölj */
	PT_HIT_VOL_DOWN,
	PT_HIT_VOL_UP,
	PT_HIT_ANSWER,
	PT_HIT_REJECT,
};

enum pt_view { PT_V_KEYPAD, PT_V_CALL, PT_V_DTMF, PT_V_INCOMING };

struct pt_ui {
	struct pk_metrics m;
	struct pk_font *font;
	int w, h;
	double w_mm, h_mm;
	int text_px, small_px, num_px, key_px, big_px;
	enum pt_view view;
	struct pk_zones zones; /* vyns zoner; id = enum pt_hit, tangenterna PT_HIT_KEY + 256 * tecken */
	struct pk_rect status, number, time;
	double key_mm; /* tangenternas höjd */
	int vol; /* högtalarens volym i procent, -1 = ingen mixer */
	long now; /* ms, för samtalets tid */
	int shown_s; /* sekunden som ritades */
	struct pk_rect damage;
};

/* Räkna ut ytan för w x h px. -1 om den är mindre än PT_MIN_*_MM. Skadar hela ytan. */
int pt_ui_layout(struct pt_ui *ui, const struct pk_metrics *m, struct pk_font *font, int w, int h);
double pt_ui_px_per_mm(const struct pt_ui *ui);
void pt_ui_damage(struct pt_ui *ui, struct pk_rect r);
/* Vyn för telefonens tillstånd (byter zoner om den ändrats). Skadar hela ytan. */
void pt_ui_update(struct pt_ui *ui, const struct pt_phone *p);
/* Klockan under ett samtal: skadar tidsraden om den visade sekunden ändrats. */
void pt_ui_tick(struct pt_ui *ui, const struct pt_phone *p, long now);
void pt_ui_set_vol(struct pt_ui *ui, int pct);
/* Rita det skadade. damage lämnas kvar; den som skickar ytan nollställer den. */
void pt_ui_render(struct pt_ui *ui, const struct pt_phone *p, struct pk_fb *fb);
/* Vad (x, y) träffar; *key = tecknet för PT_HIT_KEY. */
enum pt_hit pt_ui_hit(const struct pt_ui *ui, int x, int y, char *key);

#endif
