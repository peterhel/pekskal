/*
 * Tangentbordet i ytan PK_SURF_KBD längst ned: svensk QWERTY med åäö, shift, radera, mellanslag,
 * enter och en 123-knapp. Tangenter i mm, pekzoner utan glapp. Tangenten verkar på DOWN, ingen
 * upprepning. Nedtryckt tangent ritas om ensam och bara dess rektangel skadas.
 */
#ifndef PK_KBD_H
#define PK_KBD_H

#include <stdbool.h>
#include <stdint.h>

#include "mm.h"
#include "surface.h"
#include "touch.h"
#include "zones.h"

#define PK_KBD_ROWS 4
#define PK_KBD_COLS 11     /* enheter per rad */
#define PK_KBD_KEY_H_MM 10.0
#define PK_KBD_H_MM (PK_KBD_ROWS * PK_KBD_KEY_H_MM)

/* xkb-keysyms för de tangenter som inte är tecken. */
#define PK_KEY_BACKSPACE 0xff08
#define PK_KEY_RETURN 0xff0d

/*
 * Ett tangenttryck. utf8 är tecknet ("a", "Å", " ", "€"), "\b" för radera och "\n" för enter.
 * keysym enligt xkb: Latin-1 = kodpunkten, annars 0x01000000 | kodpunkt, € = 0x20ac,
 * PK_KEY_BACKSPACE, PK_KEY_RETURN. Shift och 123 hanteras i tangentbordet och rapporteras inte.
 */
typedef void (*pk_kbd_on_key)(void *data, const char *utf8, uint32_t keysym);

enum pk_kbd_kind { PK_KEY_CHAR, PK_KEY_SHIFT, PK_KEY_BKSP, PK_KEY_ENTER, PK_KEY_MODE };

struct pk_kbd_key {
	enum pk_kbd_kind kind;
	const char *txt[2]; /* per läge: bokstäver, 123; NULL = dold i det läget */
	struct pk_rect px;  /* i ytans koordinater */
};

struct pk_font;

struct pk_kbd {
	struct pk_comp *comp;
	struct pk_font *font;
	struct pk_metrics m;
	struct pk_rect rect; /* ytan på skärmen */
	struct pk_zones zones; /* skärmkoordinater, id = index i keys */
	struct pk_kbd_key keys[PK_KBD_ROWS * PK_KBD_COLS];
	int nkeys;
	int layer; /* 0 = bokstäver, 1 = siffror/skiljetecken */
	bool shift; /* gäller nästa tecken */
	int pressed[PK_TOUCH_SLOTS]; /* tangent per finger, -1 = ingen */
	int label_px;
	pk_kbd_on_key on_key;
	void *key_data;
};

/* Skapa ytan längst ned, rita alla tangenter och visa den. -1 vid fel. */
int pk_kbd_init(struct pk_kbd *k, struct pk_comp *comp, struct pk_font *font,
		const struct pk_metrics *m);
/* Nya mått (skärmen vriden): tangenterna längs nederkanten i den nya bredden, ritade igen. Läget
 * (bokstäver/siffror, shift) står kvar; nedtryckta fingrar glöms. Syns ytan gör den det efteråt. */
int pk_kbd_set_metrics(struct pk_kbd *k, const struct pk_metrics *m);
/* Vart tangenttrycken går. Steg 3 styr om dem till Wayland-klienten här. */
void pk_kbd_set_on_key(struct pk_kbd *k, pk_kbd_on_key cb, void *data);
/* En pekhändelse. true om tangentbordet tog den (DOWN på en tangent medan ytan syns, eller samma
 * finger sedan). */
bool pk_kbd_touch(struct pk_kbd *k, const struct pk_touch_event *ev);
/*
 * Ett tangenttryck utan pek (kontrollsocketen): ett tecken, "\b" eller "\n", till samma mottagare
 * som en tangent. Shift och läge rörs inte; tecknet behöver inte finnas på tangentbordet.
 */
void pk_kbd_send(struct pk_kbd *k, const char *utf8);
/* Läge 0 (bokstäver) eller 1 (123), som med 123-knappen; shift släpps. Ritas om bara om det ändras. */
void pk_kbd_set_layer(struct pk_kbd *k, int layer);
/* Tangenten med tecknet utf8 i nuvarande läge (gemener), -1 om den inte finns. För tester. */
int pk_kbd_find(const struct pk_kbd *k, const char *utf8);

#endif
