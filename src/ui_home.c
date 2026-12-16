#include "ui_home.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font.h"
#include "icon.h"
#include "kbd.h"

#define HOME_BG pk_rgb(0x20, 0x30, 0x48)
#define LINE_BG pk_rgb(0xf4, 0xf4, 0xf0)
#define LINE_FG pk_rgb(0x10, 0x10, 0x10)
#define LABEL_FG pk_rgb(0xf4, 0xf4, 0xf0)
#define TILE_FG pk_rgb(0x20, 0x20, 0x20)
#define TILE_BUSY pk_rgb(0x80, 0xb0, 0xe0)
#define TILE_CLOSING pk_rgb(0x90, 0x90, 0x90)
#define LINE_H_MM 12.0
#define TEXT_MM 5.0
#define LABEL_TEXT_MM 3.0
#define INITIAL_MM 8.0
#define MARK_MM 3.0
#define MARK_EDGE_MM 0.4 /* ljus kant runt kör-markeringen över en ikon */
#define ICON_RADIUS_MM 2.5
#define MARGIN_MM 4.0

static int baseline(struct pk_home *h, int size_px, struct pk_rect r)
{
	int asc, desc;
	pk_font_vmetrics(h->font, size_px, &asc, &desc);
	return r.y + (r.h - (asc + desc)) / 2 + asc;
}

/* Hur många byte av s som ryms i w px; resten ersätts med "…". */
static int fit(struct pk_home *h, int size_px, const char *s, int w)
{
	if (pk_font_width(h->font, size_px, s) <= w)
		return (int)strlen(s);
	w -= pk_font_width(h->font, size_px, "…");
	const char *p = s, *end = s;
	for (int x = 0;;) {
		const char *q = p;
		uint32_t cp = pk_utf8_next(&q);
		if (!cp || (x += pk_font_advance(h->font, size_px, cp)) > w)
			return (int)(end - s);
		end = p = q;
	}
}

/* Högtalaren: en låda och en tratt som vidgas åt höger, s px hög, vänsterkant x, mitt cy. */
static void draw_speaker(struct pk_fb *fb, int x, int cy, int s, uint32_t color)
{
	int box = s / 3;
	pk_fb_fill(fb, (struct pk_rect){ x, cy - s / 6, box, s / 3 }, color);
	for (int i = 0; i < box; i++) {
		int half = s / 6 + (s / 2 - s / 6) * i / (box > 1 ? box - 1 : 1);
		pk_fb_fill(fb, (struct pk_rect){ x + box + i, cy - half, 1, 2 * half }, color);
	}
}

static void draw_volume(struct pk_home *h, struct pk_fb *fb)
{
	struct pk_rect v = h->vol;
	int pad = pk_mm_to_px_x(&h->m, 1.0), s = h->text_px * 3 / 4;
	draw_speaker(fb, v.x + pad, v.y + v.h / 2, s, LINE_FG);
	char t[16];
	if (h->vol_muted)
		snprintf(t, sizeof(t), "tyst");
	else
		snprintf(t, sizeof(t), "%d %%", h->vol_pct);
	int x = v.x + pad + 2 * (s / 3) + pad;
	pk_font_draw(h->font, h->text_px, fb, v, x, baseline(h, h->text_px, v), t, LINE_FG);
}

static void draw_line(struct pk_home *h)
{
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	pk_fb_fill(fb, h->line, LINE_BG);
	int margin = pk_mm_to_px_x(&h->m, MARGIN_MM), y = baseline(h, h->text_px, h->line);
	if (h->app_shown) {
		int x = pk_font_draw(h->font, h->text_px, fb, h->line, h->line.x + margin, y, "< Hem", LINE_FG);
		pk_font_draw_centered(h->font, h->text_px, fb, h->close, "×", LINE_FG);
		/* Namnet i mitten av det som är kvar mellan Hem och ×. */
		struct pk_rect mid = { x + margin, h->line.y, h->close.x - x - 2 * margin, h->line.h };
		char name[PK_HOME_NAME_MAX + 4];
		int n = fit(h, h->text_px, h->app_name, mid.w);
		snprintf(name, sizeof(name), "%.*s%s", n, h->app_name, h->app_name[n] ? "…" : "");
		if (mid.w > 0)
			pk_font_draw_centered(h->font, h->text_px, fb, mid, name, LINE_FG);
	} else {
		struct pk_rect clip = h->line;
		if (h->vol_pct >= 0) {
			clip.w -= h->vol.w;
			draw_volume(h, fb);
		}
		int avail = clip.w - 2 * margin;
		/* Ryms inte allt visas slutet: hoppa över tecken framifrån tills resten ryms. */
		const char *start = h->text, *s = h->text;
		int w = pk_font_width(h->font, h->text_px, h->text);
		while (w > avail && *s) {
			w -= pk_font_advance(h->font, h->text_px, pk_utf8_next(&s));
			start = s;
		}
		pk_font_draw(h->font, h->text_px, fb, clip, h->line.x + margin, y, start, LINE_FG);
	}
	pk_surface_damage(h->comp, PK_SURF_BG, h->line);
}

static void draw_tile(struct pk_home *h, int i)
{
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	struct pk_home_tile *t = &h->tile[i];
	uint32_t bg = !t->used ? HOME_BG : t->closing ? TILE_CLOSING : t->busy ? TILE_BUSY : t->color;
	pk_fb_fill(fb, t->r, bg);
	pk_fb_fill(fb, t->label, HOME_BG);
	if (t->used) {
		bool icon = t->icon && !t->busy && !t->closing;
		if (icon) {
			struct pk_fb src = { t->icon, t->r.w, t->r.h, t->r.w };
			pk_fb_blit(fb, t->r.x, t->r.y, &src, (struct pk_rect){ 0, 0, t->r.w, t->r.h });
		} else {
			char initial[8];
			snprintf(initial, sizeof(initial), "%s", t->closing ? "×" : "…");
			if (!t->busy && !t->closing) {
				const char *s = t->name;
				pk_utf8_next(&s);
				snprintf(initial, sizeof(initial), "%.*s", (int)(s - t->name), t->name);
			}
			pk_font_draw_centered(h->font, h->initial_px, fb, t->r, initial, TILE_FG);
		}
		if (t->running) {
			int mw = pk_mm_to_px_x(&h->m, MARK_MM), mh = pk_mm_to_px_y(&h->m, MARK_MM);
			int pad = mw / 2;
			struct pk_rect mark = { t->r.x + t->r.w - mw - pad, t->r.y + pad, mw, mh };
			/* Över en ikon får markeringen en ljus kant så att den syns på mörka bilder. */
			if (icon) {
				int e = pk_mm_to_px_x(&h->m, MARK_EDGE_MM);
				e = e < 1 ? 1 : e;
				pk_fb_fill(fb, (struct pk_rect){ mark.x - e, mark.y - e, mark.w + 2 * e, mark.h + 2 * e }, LABEL_FG);
			}
			pk_fb_fill(fb, mark, TILE_FG);
		}
		char name[PK_HOME_NAME_MAX + 4];
		int n = fit(h, h->label_px, t->name, t->label.w);
		snprintf(name, sizeof(name), "%.*s%s", n, t->name, t->name[n] ? "…" : "");
		pk_font_draw_centered(h->font, h->label_px, fb, t->label, name, LABEL_FG);
	}
	pk_surface_damage(h->comp, PK_SURF_BG, t->r);
	pk_surface_damage(h->comp, PK_SURF_BG, t->label);
}

/*
 * Rutnätet: så många kolumner som ryms med minst GAP mellan rutorna, centrerat; rader från
 * textraden och nedåt så länge ruta + namn ryms ovanför tangentbordet.
 */
static int layout(struct pk_home *h)
{
	const struct pk_metrics *m = &h->m;
	const double t = PK_HOME_TILE_MM, l = PK_HOME_LABEL_MM, g = PK_HOME_GAP_MM;
	double top = LINE_H_MM + PK_HOME_MARGIN_MM, bottom = m->h_mm - PK_KBD_H_MM;
	int cols = (int)((m->w_mm - 2 * PK_HOME_MARGIN_MM + g) / (t + g));
	int rows = (int)((bottom - top + g) / (t + l + g));
	if (cols < 1 || rows < 1)
		return 0;
	double x0 = (m->w_mm - (cols * t + (cols - 1) * g)) / 2;
	for (int r = 0; r < rows; r++) {
		for (int c = 0; c < cols && h->ntiles < PK_HOME_TILES_MAX; c++) {
			double x = x0 + c * (t + g), y = top + r * (t + l + g);
			int i = h->ntiles;
			if (pk_zones_add(&h->zones, m, i, x, y, t, t + l))
				return -1;
			h->tile[i].r = pk_mm_rect(m, x, y, t, t);
			/* Namnet får bredden av rutan plus halva mellanrummet på var sida. */
			h->tile[i].label = pk_mm_rect(m, x - g / 2, y + t, t + g, l);
			h->ntiles++;
		}
	}
	return 0;
}

int pk_home_init(struct pk_home *h, struct pk_comp *comp, struct pk_font *font,
		 const struct pk_metrics *m)
{
	memset(h, 0, sizeof(*h));
	h->comp = comp;
	h->font = font;
	h->m = *m;
	h->text_px = pk_mm_to_px_y(m, TEXT_MM);
	h->label_px = pk_mm_to_px_y(m, LABEL_TEXT_MM);
	h->initial_px = pk_mm_to_px_y(m, INITIAL_MM);
	h->line = pk_mm_rect(m, 0, 0, m->w_mm, LINE_H_MM);
	h->close = pk_mm_rect(m, m->w_mm - PK_HOME_CLOSE_MM, 0, PK_HOME_CLOSE_MM, LINE_H_MM);
	h->vol = pk_mm_rect(m, m->w_mm - PK_HOME_VOL_MM, 0, PK_HOME_VOL_MM, LINE_H_MM);
	h->vol_pct = -1;
	if (layout(h))
		return -1;
	if (pk_surface_alloc(comp, PK_SURF_BG, 0, 0, m->w_px, m->h_px))
		return -1;
	struct pk_fb *fb = pk_surface_fb(comp, PK_SURF_BG);
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, fb->w, fb->h }, HOME_BG);
	pk_surface_set_visible(comp, PK_SURF_BG, true);
	draw_line(h);
	return 0;
}

void pk_home_set_on_app(struct pk_home *h, pk_home_on_app cb, void *data)
{
	h->on_app = cb;
	h->app_data = data;
}

void pk_home_set_tile(struct pk_home *h, int i, const char *name, uint32_t color)
{
	if (i < 0 || i >= h->ntiles)
		return;
	struct pk_home_tile *t = &h->tile[i];
	free(t->icon);
	t->icon = NULL;
	t->used = name != NULL;
	snprintf(t->name, sizeof(t->name), "%s", name ? name : "");
	t->color = color;
	t->running = t->busy = t->closing = false;
	draw_tile(h, i);
}

int pk_home_set_tile_icon(struct pk_home *h, int i, const char *icon, FILE *err)
{
	if (i < 0 || i >= h->ntiles || !h->tile[i].used)
		return -1;
	struct pk_home_tile *t = &h->tile[i];
	char path[512];
	if (pk_icon_find(icon, PK_ICON_ROOT, path, sizeof(path), err))
		return -1;
	uint32_t *px = malloc((size_t)t->r.w * t->r.h * sizeof(*px));
	int radius = pk_mm_to_px_x(&h->m, ICON_RADIUS_MM);
	if (!px || pk_icon_load(path, t->r.w, t->r.h, t->color, radius, HOME_BG, px, err)) {
		if (!px && err)
			fprintf(err, "pekskal: ikon %s: slut på minne, rutan får en bokstav\n", icon);
		free(px);
		return -1;
	}
	free(t->icon);
	t->icon = px;
	draw_tile(h, i);
	return 0;
}

void pk_home_finish(struct pk_home *h)
{
	for (int i = 0; i < h->ntiles; i++) {
		free(h->tile[i].icon);
		h->tile[i].icon = NULL;
	}
}

void pk_home_set_tile_state(struct pk_home *h, int i, bool running, bool busy, bool closing)
{
	if (i < 0 || i >= h->ntiles)
		return;
	struct pk_home_tile *t = &h->tile[i];
	if (t->running == running && t->busy == busy && t->closing == closing)
		return;
	t->running = running;
	t->busy = busy;
	t->closing = closing;
	draw_tile(h, i);
}

void pk_home_set_volume(struct pk_home *h, int pct, bool muted)
{
	if (pct < 0)
		pct = -1;
	if (h->vol_pct == pct && h->vol_muted == muted)
		return;
	h->vol_pct = pct;
	h->vol_muted = muted;
	if (!h->app_shown)
		draw_line(h);
}

void pk_home_set_on_volume(struct pk_home *h, void (*cb)(void *data), void *data)
{
	h->on_volume = cb;
	h->vol_data = data;
}

void pk_home_set_app_shown(struct pk_home *h, const char *name)
{
	if (h->app_shown == (name != NULL) && (!name || !strcmp(h->app_name, name)))
		return;
	h->app_shown = name != NULL;
	snprintf(h->app_name, sizeof(h->app_name), "%s", name ? name : "");
	draw_line(h);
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
	struct pk_rect pt = { ev->x, ev->y, 1, 1 };
	if (h->app_shown && pk_rect_contains(h->line, pt)) {
		if (h->on_app)
			h->on_app(h->app_data, pk_rect_contains(h->close, pt) ? PK_HOME_CLOSE : PK_HOME_HOME);
		return true;
	}
	if (!h->app_shown && h->vol_pct >= 0 && pk_rect_contains(h->vol, pt)) {
		if (h->on_volume)
			h->on_volume(h->vol_data);
		return true;
	}
	const struct pk_zone *z = pk_zones_hit(&h->zones, ev->x, ev->y);
	if (!z || !h->tile[z->id].used)
		return false;
	if (h->on_app)
		h->on_app(h->app_data, z->id);
	return true;
}
