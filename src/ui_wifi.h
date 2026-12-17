/*
 * Wifimenyn i PK_SURF_WIFI, mitt på skärmen i strömmenyns stil: överst statusraderna (wifi.h,
 * pk_wifi_menu_text: läget, adressen, signalen, senaste felet och när), under dem knapparna
 * Anslut igen / Starta om wifi / Starta om drivrutinen / Stäng.
 * - öppnas med tryck på wifisymbolen i hemmets textrad; ytans buffert finns bara medan menyn visas;
 * - menyn tar alla nya tryck medan den är öppen; ett val gäller när fingret släpps på samma knapp.
 *   Ett tryck utanför menyn stänger den, liksom Stäng;
 * - stegknapparna lämnar menyn öppen så att statusraderna visar hur det går (pk_wifimenu_set).
 *   Medan ett steg kör (busy) är de gråa och gör ingenting.
 * Menyn vet inget om vakten: valet går till anroparen, som kör stegen (pk_wifi_manual).
 */
#ifndef PK_UI_WIFI_H
#define PK_UI_WIFI_H

#include <stdbool.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"

#define PK_WIFIMENU_W_MM 80.0
#define PK_WIFIMENU_BTN_H_MM 12.0
#define PK_WIFIMENU_LINE_MM 6.0
#define PK_WIFIMENU_LINES 5
#define PK_WIFIMENU_PAD_MM 4.0
#define PK_WIFIMENU_TEXT_MAX 256

enum pk_wifimenu_choice {
	PK_WIFIMENU_CONNECT,
	PK_WIFIMENU_RADIO,
	PK_WIFIMENU_MODULE,
	PK_WIFIMENU_CLOSE,
	PK_WIFIMENU_BUTTONS
};

struct pk_font;

struct pk_wifimenu {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	bool open;
	bool busy; /* ett steg kör: stegknapparna gråa */
	char text[PK_WIFIMENU_TEXT_MAX]; /* statusraderna, åtskilda av '\n' */
	struct pk_rect rect;                     /* menyn på skärmen */
	struct pk_rect lines;                    /* statusraderna, i menyns koordinater */
	struct pk_rect btn[PK_WIFIMENU_BUTTONS]; /* i menyns koordinater */
	int text_px, line_px, line_h;
	int pressed;                 /* knappen menyns finger gick ned på, -1 = ingen */
	bool owned[PK_TOUCH_SLOTS]; /* fingret gick ned medan menyn var öppen */
};

/* Måtten; ingen yta förrän menyn visas. */
void pk_wifimenu_init(struct pk_wifimenu *w, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m);
/* Skärmen vriden: menyn mitt på med de nya måtten; är den öppen ritas den igen. -1 utan minne (då
 * stängs den). */
int pk_wifimenu_set_metrics(struct pk_wifimenu *w, const struct pk_metrics *m);
/* Visa menyn med statusraderna text. -1 utan minne. */
int pk_wifimenu_show(struct pk_wifimenu *w, const char *text, bool busy);
/* Nya statusrader eller busy: ritas om bara om något ändrats och menyn visas. */
void pk_wifimenu_set(struct pk_wifimenu *w, const char *text, bool busy);
/* Stäng menyn och släpp ytan. */
void pk_wifimenu_hide(struct pk_wifimenu *w);
/*
 * Pekhändelse (skärmkoordinater): true om menyn tog den (DOWN medan den är öppen, och samma
 * fingers MOTION och UP). *choice blir valet när fingret släpps på en knapp, annars -1. Stäng och
 * tryck utanför stänger menyn.
 */
bool pk_wifimenu_touch(struct pk_wifimenu *w, const struct pk_touch_event *ev, int *choice);

#endif
