#include "ui_wifi.h"

#include <stdio.h>
#include <string.h>

#include "font.h"
#include "zones.h"

/* Som strömmenyn (power.c). */
#define MENU_BG pk_rgb(0x30, 0x34, 0x3c)
#define BTN_BG pk_rgb(0x50, 0x58, 0x66)
#define BTN_DOWN pk_rgb(0x70, 0x90, 0xc0)
#define BTN_BUSY pk_rgb(0x40, 0x44, 0x4c)
#define TEXT_FG pk_rgb(0xf4, 0xf4, 0xf0)
#define TEXT_BUSY pk_rgb(0x90, 0x94, 0x9c)
#define TEXT_MM 5.0
#define LINE_TEXT_MM 3.8
#define GAP_MM 3.0

static const char *const labels[PK_WIFIMENU_BUTTONS] = { "Anslut igen", "Starta om wifi", "Starta om drivrutinen",
							 "Stäng" };

static bool step_button(int i)
{
	return i != PK_WIFIMENU_CLOSE;
}

static void draw(struct pk_wifimenu *w)
{
	struct pk_fb *fb = pk_surface_fb(w->comp, PK_SURF_WIFI);
	struct pk_rect all = { 0, 0, w->rect.w, w->rect.h };
	pk_fb_fill(fb, all, MENU_BG);
	int asc, desc;
	pk_font_vmetrics(w->font, w->line_px, &asc, &desc);
	const char *p = w->text;
	for (int i = 0; i < PK_WIFIMENU_LINES && *p; i++) {
		const char *nl = strchr(p, '\n');
		int n = nl ? (int)(nl - p) : (int)strlen(p);
		char line[PK_WIFIMENU_TEXT_MAX];
		snprintf(line, sizeof(line), "%.*s", n, p);
		struct pk_rect r = { w->lines.x, w->lines.y + i * w->line_h, w->lines.w, w->line_h };
		pk_font_draw(w->font, w->line_px, fb, r, r.x, r.y + (r.h - (asc + desc)) / 2 + asc, line, TEXT_FG);
		p += n + (nl != NULL);
	}
	for (int i = 0; i < PK_WIFIMENU_BUTTONS; i++) {
		bool dim = w->busy && step_button(i);
		pk_fb_fill(fb, w->btn[i], i == w->pressed ? BTN_DOWN : dim ? BTN_BUSY : BTN_BG);
		pk_font_draw_centered(w->font, w->text_px, fb, w->btn[i], labels[i], dim ? TEXT_BUSY : TEXT_FG);
	}
	pk_surface_damage(w->comp, PK_SURF_WIFI, all);
}

/* Statusraderna överst, knapparna under varandra. Ryms de inte (skärmen ligger) blir knapparna lägre. */
static void layout(struct pk_wifimenu *w)
{
	const struct pk_metrics *m = &w->m;
	double pad = PK_WIFIMENU_PAD_MM;
	double mw = m->w_mm - 2 * pad < PK_WIFIMENU_W_MM ? m->w_mm - 2 * pad : PK_WIFIMENU_W_MM;
	double lines = PK_WIFIMENU_LINES * PK_WIFIMENU_LINE_MM, gaps = PK_WIFIMENU_BUTTONS * GAP_MM;
	double bh = PK_WIFIMENU_BTN_H_MM, room = m->h_mm - 4 * pad - lines - gaps;
	if (bh * PK_WIFIMENU_BUTTONS > room)
		bh = room / PK_WIFIMENU_BUTTONS;
	double h = 2 * pad + lines + gaps + PK_WIFIMENU_BUTTONS * bh, x = (m->w_mm - mw) / 2, y = (m->h_mm - h) / 2;
	w->rect = pk_mm_rect(m, x, y, mw, h);
	struct pk_rect l = pk_mm_rect(m, x + pad, y + pad, mw - 2 * pad, lines);
	w->lines = (struct pk_rect){ l.x - w->rect.x, l.y - w->rect.y, l.w, l.h };
	w->line_h = l.h / PK_WIFIMENU_LINES;
	for (int i = 0; i < PK_WIFIMENU_BUTTONS; i++) {
		struct pk_rect b = pk_mm_rect(m, x + pad, y + pad + lines + GAP_MM + i * (bh + GAP_MM), mw - 2 * pad, bh);
		w->btn[i] = (struct pk_rect){ b.x - w->rect.x, b.y - w->rect.y, b.w, b.h };
	}
}

void pk_wifimenu_init(struct pk_wifimenu *w, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m)
{
	memset(w, 0, sizeof(*w));
	w->comp = comp;
	w->font = font;
	w->m = *m;
	w->pressed = -1;
	w->text_px = pk_mm_to_px_y(m, TEXT_MM);
	w->line_px = pk_mm_to_px_y(m, LINE_TEXT_MM);
	layout(w);
}

static int alloc(struct pk_wifimenu *w)
{
	if (pk_surface_alloc(w->comp, PK_SURF_WIFI, w->rect.x, w->rect.y, w->rect.w, w->rect.h))
		return -1;
	draw(w);
	pk_surface_set_visible(w->comp, PK_SURF_WIFI, true);
	return 0;
}

int pk_wifimenu_set_metrics(struct pk_wifimenu *w, const struct pk_metrics *m)
{
	w->m = *m;
	w->pressed = -1;
	layout(w);
	if (w->open && alloc(w)) {
		pk_wifimenu_hide(w);
		return -1;
	}
	return 0;
}

int pk_wifimenu_show(struct pk_wifimenu *w, const char *text, bool busy)
{
	snprintf(w->text, sizeof(w->text), "%s", text);
	w->busy = busy;
	w->pressed = -1;
	if (w->open) {
		draw(w);
		return 0;
	}
	if (alloc(w))
		return -1;
	w->open = true;
	return 0;
}

void pk_wifimenu_set(struct pk_wifimenu *w, const char *text, bool busy)
{
	if (w->busy == busy && !strcmp(w->text, text))
		return;
	snprintf(w->text, sizeof(w->text), "%s", text);
	w->busy = busy;
	if (w->open)
		draw(w);
}

void pk_wifimenu_hide(struct pk_wifimenu *w)
{
	w->open = false;
	w->pressed = -1;
	pk_surface_free(w->comp, PK_SURF_WIFI);
}

/* Vilken knapp (x, y) på skärmen träffar, -1 = ingen. */
static int hit(const struct pk_wifimenu *w, int x, int y)
{
	for (int i = 0; i < PK_WIFIMENU_BUTTONS; i++) {
		struct pk_rect b = w->btn[i];
		b.x += w->rect.x;
		b.y += w->rect.y;
		if (pk_rect_contains(b, (struct pk_rect){ x, y, 1, 1 }))
			return i;
	}
	return -1;
}

bool pk_wifimenu_touch(struct pk_wifimenu *w, const struct pk_touch_event *ev, int *choice)
{
	*choice = -1;
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return w->open;
	if (ev->type == PK_TOUCH_DOWN)
		w->owned[ev->slot] = w->open;
	bool own = w->owned[ev->slot];
	if (ev->type == PK_TOUCH_UP)
		w->owned[ev->slot] = false;
	if (!own || !w->open)
		return own;
	int b = hit(w, ev->x, ev->y);
	if (ev->type == PK_TOUCH_DOWN) {
		if (!pk_rect_contains(w->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 })) {
			pk_wifimenu_hide(w);
			return true;
		}
		w->pressed = b >= 0 && w->busy && step_button(b) ? -1 : b;
		draw(w);
	} else if (ev->type == PK_TOUCH_UP) {
		int was = w->pressed;
		w->pressed = -1;
		if (was >= 0 && was == b) {
			*choice = b;
			if (b == PK_WIFIMENU_CLOSE) {
				pk_wifimenu_hide(w);
				return true;
			}
		}
		draw(w);
	}
	return true;
}
