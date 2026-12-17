#include "kbd.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

#define COL_BG pk_rgb(0x18, 0x1c, 0x24)
#define COL_KEY pk_rgb(0x3a, 0x40, 0x4c)
#define COL_SPECIAL pk_rgb(0x2a, 0x30, 0x3a)
#define COL_DOWN pk_rgb(0x70, 0x90, 0xc0)
#define COL_ACTIVE pk_rgb(0x50, 0x68, 0x90)
#define COL_FG pk_rgb(0xf0, 0xf0, 0xf0)
#define KEY_GAP_MM 0.6 /* bara ritat; zonerna möts utan glapp */
#define LABEL_MM 4.5

struct kdef {
	enum pk_kbd_kind kind;
	int units;
	const char *txt[2];
};

#define C(a, b) { PK_KEY_CHAR, 1, { a, b } }
static const struct kdef rows[PK_KBD_ROWS][PK_KBD_COLS] = {
	{ C("q", "1"), C("w", "2"), C("e", "3"), C("r", "4"), C("t", "5"), C("y", "6"),
	  C("u", "7"), C("i", "8"), C("o", "9"), C("p", "0"), C("å", "-") },
	{ C("a", "@"), C("s", "#"), C("d", "%"), C("f", "&"), C("g", "*"), C("h", "("),
	  C("j", ")"), C("k", "/"), C("l", ":"), C("ö", ";"), C("ä", "'") },
	{ { PK_KEY_SHIFT, 2, { "Shift", NULL } }, C("z", "!"), C("x", "?"), C("c", "\""),
	  C("v", "_"), C("b", "+"), C("n", "="), C("m", "€"),
	  { PK_KEY_BKSP, 2, { "Radera", "Radera" } } },
	{ { PK_KEY_MODE, 2, { "123", "ABC" } }, C(",", ","),
	  { PK_KEY_CHAR, 5, { " ", " " } }, C(".", "."),
	  { PK_KEY_ENTER, 2, { "Enter", "Enter" } } },
};
#undef C

/* Versal för det som kan bli versal; allt annat oförändrat. */
static const char *upper(const char *s)
{
	static const char *const map[][2] = { { "å", "Å" }, { "ä", "Ä" }, { "ö", "Ö" } };
	static char buf[2];
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (!strcmp(s, map[i][0]))
			return map[i][1];
	if (s[0] >= 'a' && s[0] <= 'z' && !s[1]) {
		buf[0] = s[0] - 'a' + 'A';
		buf[1] = 0;
		return buf;
	}
	return s;
}

static uint32_t keysym(const char *utf8)
{
	uint32_t cp = pk_utf8_next(&utf8);
	if (cp < 0x100 || cp == 0x20ac)
		return cp;
	return 0x01000000 | cp;
}

static const char *label(const struct pk_kbd *k, const struct pk_kbd_key *key)
{
	const char *t = key->txt[k->layer];
	return key->kind == PK_KEY_CHAR && k->shift ? upper(t) : t;
}

static bool is_pressed(const struct pk_kbd *k, int i)
{
	for (int s = 0; s < PK_TOUCH_SLOTS; s++)
		if (k->pressed[s] == i)
			return true;
	return false;
}

static void draw_key(struct pk_kbd *k, int i)
{
	struct pk_fb *fb = pk_surface_fb(k->comp, PK_SURF_KBD);
	const struct pk_kbd_key *key = &k->keys[i];
	int gx = pk_mm_to_px_x(&k->m, KEY_GAP_MM), gy = pk_mm_to_px_y(&k->m, KEY_GAP_MM);
	struct pk_rect cap = { key->px.x + gx, key->px.y + gy, key->px.w - 2 * gx, key->px.h - 2 * gy };
	uint32_t bg = key->kind == PK_KEY_CHAR ? COL_KEY : COL_SPECIAL;
	if (key->kind == PK_KEY_SHIFT && k->shift)
		bg = COL_ACTIVE;
	if (is_pressed(k, i))
		bg = COL_DOWN;
	pk_fb_fill(fb, key->px, COL_BG);
	pk_surface_damage(k->comp, PK_SURF_KBD, key->px);
	if (!key->txt[k->layer]) /* tangenten finns inte i det här läget */
		return;
	pk_fb_fill(fb, cap, bg);
	int size = key->kind == PK_KEY_CHAR ? k->label_px : k->label_px * 3 / 4;
	pk_font_draw_centered(k->font, size, fb, cap, label(k, key), COL_FG);
}

static void draw_all(struct pk_kbd *k)
{
	struct pk_fb *fb = pk_surface_fb(k->comp, PK_SURF_KBD);
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, fb->w, fb->h }, COL_BG);
	for (int i = 0; i < k->nkeys; i++)
		draw_key(k, i);
}

/* Tangenterna och ytan längst ned för måtten m; ytan syns om vis. */
static int layout(struct pk_kbd *k, const struct pk_metrics *m, bool vis)
{
	k->m = *m;
	k->nkeys = 0;
	pk_zones_clear(&k->zones);
	for (int s = 0; s < PK_TOUCH_SLOTS; s++)
		k->pressed[s] = -1;
	double top = m->h_mm - PK_KBD_H_MM, unit = (double)m->w_mm / PK_KBD_COLS;
	if (unit < PK_ZONE_MIN_MM || top < 0) {
		fprintf(stderr,
			"pekskal: panelen %dx%d mm är för liten för tangentbordet (minst %.0f mm bred, "
			"%.0f mm hög); ange rätt storlek med --mm BREDDxHÖJD\n",
			m->w_mm, m->h_mm, PK_KBD_COLS * PK_ZONE_MIN_MM, PK_KBD_H_MM);
		return -1;
	}
	k->rect = pk_mm_rect(m, 0, top, m->w_mm, PK_KBD_H_MM);
	k->label_px = pk_mm_to_px_y(m, LABEL_MM);
	for (int r = 0; r < PK_KBD_ROWS; r++) {
		int col = 0;
		for (const struct kdef *d = rows[r]; col < PK_KBD_COLS && d->units; d++) {
			double x = col * unit, y = top + r * PK_KBD_KEY_H_MM;
			if (pk_zones_add(&k->zones, m, k->nkeys, x, y, d->units * unit, PK_KBD_KEY_H_MM))
				return -1;
			struct pk_kbd_key *key = &k->keys[k->nkeys++];
			key->kind = d->kind;
			key->txt[0] = d->txt[0];
			key->txt[1] = d->txt[1];
			key->px = k->zones.z[k->zones.n - 1].px;
			key->px.x -= k->rect.x;
			key->px.y -= k->rect.y;
			col += d->units;
		}
	}
	if (pk_surface_alloc(k->comp, PK_SURF_KBD, k->rect.x, k->rect.y, k->rect.w, k->rect.h))
		return -1;
	pk_surface_set_visible(k->comp, PK_SURF_KBD, vis);
	draw_all(k);
	return 0;
}

int pk_kbd_init(struct pk_kbd *k, struct pk_comp *comp, struct pk_font *font,
		const struct pk_metrics *m)
{
	memset(k, 0, sizeof(*k));
	k->comp = comp;
	k->font = font;
	return layout(k, m, true);
}

int pk_kbd_set_metrics(struct pk_kbd *k, const struct pk_metrics *m)
{
	return layout(k, m, k->comp->surf[PK_SURF_KBD].visible);
}

void pk_kbd_set_on_key(struct pk_kbd *k, pk_kbd_on_key cb, void *data)
{
	k->on_key = cb;
	k->key_data = data;
}

static void emit(struct pk_kbd *k, const char *utf8, uint32_t sym)
{
	if (k->on_key)
		k->on_key(k->key_data, utf8, sym);
}

static void press(struct pk_kbd *k, int i)
{
	const struct pk_kbd_key *key = &k->keys[i];
	if (!key->txt[k->layer])
		return;
	switch (key->kind) {
	case PK_KEY_CHAR: {
		const char *t = label(k, key);
		emit(k, t, keysym(t));
		if (k->shift) {
			k->shift = false;
			draw_all(k);
		}
		break;
	}
	case PK_KEY_SHIFT:
		k->shift = !k->shift;
		draw_all(k);
		break;
	case PK_KEY_MODE:
		k->layer ^= 1;
		k->shift = false;
		draw_all(k);
		break;
	case PK_KEY_BKSP: emit(k, "\b", PK_KEY_BACKSPACE); break;
	case PK_KEY_ENTER: emit(k, "\n", PK_KEY_RETURN); break;
	}
}

bool pk_kbd_touch(struct pk_kbd *k, const struct pk_touch_event *ev)
{
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return false;
	int *p = &k->pressed[ev->slot];
	if (ev->type != PK_TOUCH_DOWN) {
		if (*p < 0)
			return false;
		if (ev->type == PK_TOUCH_UP) {
			int i = *p;
			*p = -1;
			draw_key(k, i);
		}
		return true;
	}
	if (*p >= 0) { /* missat UP för samma slot */
		int i = *p;
		*p = -1;
		draw_key(k, i);
	}
	const struct pk_zone *z = k->comp->surf[PK_SURF_KBD].visible ? pk_zones_hit(&k->zones, ev->x, ev->y) : NULL;
	if (!z)
		return false;
	if (!k->keys[z->id].txt[k->layer])
		return true; /* dold tangent: tar trycket men gör inget */
	*p = z->id;
	/* Markera först, så att en omritning av allt (shift, 123) får rätt färg på tangenten. */
	draw_key(k, z->id);
	press(k, z->id);
	return true;
}

void pk_kbd_set_layer(struct pk_kbd *k, int layer)
{
	if (k->layer == layer)
		return;
	k->layer = layer;
	k->shift = false;
	draw_all(k);
}

void pk_kbd_send(struct pk_kbd *k, const char *utf8)
{
	uint32_t sym = !strcmp(utf8, "\b") ? PK_KEY_BACKSPACE : !strcmp(utf8, "\n") ? PK_KEY_RETURN : keysym(utf8);
	emit(k, utf8, sym);
}

int pk_kbd_find(const struct pk_kbd *k, const char *utf8)
{
	for (int i = 0; i < k->nkeys; i++)
		if (k->keys[i].kind == PK_KEY_CHAR && k->keys[i].txt[k->layer] &&
		    !strcmp(k->keys[i].txt[k->layer], utf8))
			return i;
	return -1;
}
