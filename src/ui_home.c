#include "ui_home.h"

#include <stdio.h>
#include <string.h>

#include "font.h"
#include "kbd.h"

#define HOME_BG pk_rgb(0x20, 0x30, 0x48)
#define LINE_BG pk_rgb(0xf4, 0xf4, 0xf0)
#define LINE_FG pk_rgb(0x10, 0x10, 0x10)
#define TILE_BG pk_rgb(0xf0, 0xc0, 0x40)
#define TILE_FG pk_rgb(0x20, 0x20, 0x20)
#define TILE_BUSY pk_rgb(0x80, 0xb0, 0xe0)
#define LINE_H_MM 12.0
#define TEXT_MM 5.0
#define MARGIN_MM 4.0
#define TILE_MM 22.0

static void draw_line(struct pk_home *h)
{
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	pk_fb_fill(fb, h->line, LINE_BG);
	int margin = pk_mm_to_px_x(&h->m, MARGIN_MM), avail = h->line.w - 2 * margin;
	/* Ryms inte allt visas slutet: hoppa över tecken framifrån tills resten ryms. */
	const char *start = h->text, *s = h->text;
	int w = pk_font_width(h->font, h->text_px, h->text);
	while (w > avail && *s) {
		w -= pk_font_advance(h->font, h->text_px, pk_utf8_next(&s));
		start = s;
	}
	if (h->app_shown)
		start = "< Hem";
	int asc, desc;
	pk_font_vmetrics(h->font, h->text_px, &asc, &desc);
	int y = h->line.y + (h->line.h - (asc + desc)) / 2 + asc;
	pk_font_draw(h->font, h->text_px, fb, h->line, h->line.x + margin, y, start, LINE_FG);
	pk_surface_damage(h->comp, PK_SURF_BG, h->line);
}

static void draw_tile(struct pk_home *h, int i)
{
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	pk_fb_fill(fb, h->tile[i], h->busy ? TILE_BUSY : TILE_BG);
	pk_font_draw_centered(h->font, h->text_px, fb, h->tile[i], h->busy ? "…" : "App", TILE_FG);
	pk_surface_damage(h->comp, PK_SURF_BG, h->tile[i]);
}

int pk_home_init(struct pk_home *h, struct pk_comp *comp, struct pk_font *font,
		 const struct pk_metrics *m)
{
	memset(h, 0, sizeof(*h));
	h->comp = comp;
	h->font = font;
	h->m = *m;
	h->text_px = pk_mm_to_px_y(m, TEXT_MM);
	h->line = pk_mm_rect(m, 0, 0, m->w_mm, LINE_H_MM);
	for (int i = 0; i < PK_HOME_APPS; i++) {
		double x = MARGIN_MM + i * (TILE_MM + MARGIN_MM), y = LINE_H_MM + MARGIN_MM;
		if (pk_zones_add(&h->zones, m, i, x, y, TILE_MM, TILE_MM))
			return -1; /* går bara fel om listan är full */
		h->tile[i] = h->zones.z[i].px;
	}
	if (pk_surface_alloc(comp, PK_SURF_BG, 0, 0, m->w_px, m->h_px))
		return -1;
	struct pk_fb *fb = pk_surface_fb(comp, PK_SURF_BG);
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, fb->w, fb->h }, HOME_BG);
	pk_surface_set_visible(comp, PK_SURF_BG, true);
	for (int i = 0; i < PK_HOME_APPS; i++)
		draw_tile(h, i);
	draw_line(h);
	return 0;
}

void pk_home_set_on_app(struct pk_home *h, pk_home_on_app cb, void *data)
{
	h->on_app = cb;
	h->app_data = data;
}

void pk_home_set_app_shown(struct pk_home *h, bool shown)
{
	if (h->app_shown == shown)
		return;
	h->app_shown = shown;
	draw_line(h);
}

void pk_home_set_busy(struct pk_home *h, bool busy)
{
	if (h->busy == busy)
		return;
	h->busy = busy;
	for (int i = 0; i < PK_HOME_APPS; i++)
		draw_tile(h, i);
}

void pk_home_type(void *home, const char *utf8, uint32_t keysym)
{
	struct pk_home *h = home;
	if (keysym == PK_KEY_BACKSPACE) { /* radera ett helt UTF-8-tecken */
		while (h->len > 0 && (h->text[--h->len] & 0xc0) == 0x80)
			;
	} else if (keysym == PK_KEY_RETURN) {
		h->len = 0;
	} else {
		size_t n = strlen(utf8);
		if (h->len + n >= PK_HOME_TEXT_MAX)
			return;
		memcpy(h->text + h->len, utf8, n);
		h->len += n;
	}
	h->text[h->len] = 0;
	draw_line(h);
}

bool pk_home_touch(struct pk_home *h, const struct pk_touch_event *ev)
{
	if (ev->type != PK_TOUCH_DOWN)
		return false;
	if (h->app_shown && pk_rect_contains(h->line, (struct pk_rect){ ev->x, ev->y, 1, 1 })) {
		if (h->on_app)
			h->on_app(h->app_data, PK_HOME_HOME);
		return true;
	}
	const struct pk_zone *z = pk_zones_hit(&h->zones, ev->x, ev->y);
	if (!z)
		return false;
	if (h->on_app)
		h->on_app(h->app_data, z->id);
	return true;
}
