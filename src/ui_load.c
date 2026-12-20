#include "ui_load.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "font.h"
#include "utf8.h"

/* Hemmets färger (ui_home.c): bakgrund, namn, rubriker, rutans gula och dess text. */
#define LOAD_BG pk_rgb(0x20, 0x30, 0x48)
#define NAME_FG pk_rgb(0xf4, 0xf4, 0xf0)
#define MARK_FG pk_rgb(0x90, 0xa4, 0xc0)
#define LOGO_BG pk_rgb(0xf0, 0xc0, 0x40)
#define LOGO_FG pk_rgb(0x20, 0x20, 0x20)
#define DOT_ON NAME_FG
#define DOT_OFF pk_rgb(0x48, 0x5a, 0x78)
#define NAME_MM 6.0
#define NAME_H_MM 10.0
#define FAIL_MM 5.0
#define GAP_MM 5.0
#define RING_MM 7.0 /* punkternas avstånd från ringens mitt */
#define DOT_MM 2.4
#define LOGO_MM 8.0
#define LOGO_TEXT_MM 4.5
#define INITIAL_MM 10.0
#define RADIUS_MM 2.5
#define MARK_MM 3.5
#define MARK_H_MM 10.0 /* raden nederst med 'pekskal' */

void pk_load_init(struct pk_load *l, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m)
{
	memset(l, 0, sizeof(*l));
	l->comp = comp;
	l->font = font;
	l->m = *m;
}

static int px(const struct pk_load *l, double mm)
{
	return pk_mm_to_px_x(&l->m, mm);
}

/* r fylld med rundade hörn (radien rad px); hörnens utsida lämnas. */
static void fill_round(struct pk_fb *fb, struct pk_rect r, int rad, uint32_t color)
{
	rad = rad * 2 > r.w ? r.w / 2 : rad * 2 > r.h ? r.h / 2 : rad;
	for (int y = 0; y < r.h; y++) {
		/* Avståndet från hörnets mitt i y, och hur långt in kanten då ligger. */
		double dy = y < rad ? rad - y - 0.5 : y >= r.h - rad ? y - (r.h - rad) + 0.5 : 0;
		int in = dy > 0 ? (int)lround(rad - sqrt((double)rad * rad - dy * dy)) : 0;
		pk_fb_fill(fb, (struct pk_rect){ r.x + in, r.y + y, r.w - 2 * in, 1 }, color);
	}
}

static void draw_dot(struct pk_load *l, struct pk_fb *fb, int k)
{
	struct pk_rect r = l->dot[k];
	pk_fb_fill(fb, r, LOAD_BG);
	fill_round(fb, r, r.w / 2, k == l->phase ? DOT_ON : DOT_OFF);
}

static void draw(struct pk_load *l)
{
	const char *name = l->name;
	const uint32_t *icon = l->icon;
	uint32_t color = l->color;
	int iw = l->iw, ih = l->ih;
	struct pk_fb *fb = pk_surface_fb(l->comp, PK_SURF_LOAD);
	int w = fb->w, h = fb->h;
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, w, h }, LOAD_BG);
	int gap = px(l, GAP_MM), name_h = px(l, NAME_H_MM), ring = px(l, RING_MM), dot = px(l, DOT_MM);
	int ring_d = 2 * ring + dot;
	int y = (h - (ih + gap + name_h + gap + ring_d)) / 2;

	struct pk_rect ir = { (w - iw) / 2, y, iw, ih };
	if (icon) {
		pk_fb_blit(fb, ir.x, ir.y, &(struct pk_fb){ (uint32_t *)icon, iw, ih, iw }, (struct pk_rect){ 0, 0, iw, ih });
	} else {
		fill_round(fb, ir, px(l, RADIUS_MM), color);
		const char *s = name;
		pk_utf8_next(&s);
		char initial[8];
		snprintf(initial, sizeof(initial), "%.*s", (int)(s - name), name);
		pk_font_draw_centered(l->font, px(l, INITIAL_MM), fb, ir, initial, LOGO_FG);
	}
	y += ih + gap;
	l->name_r = (struct pk_rect){ 0, y, w, name_h };
	pk_font_draw_centered(l->font, px(l, NAME_MM), fb, l->name_r, name, NAME_FG);
	y += name_h + gap;

	l->ring_r = (struct pk_rect){ (w - ring_d) / 2, y, ring_d, ring_d };
	int cx = l->ring_r.x + ring_d / 2, cy = y + ring_d / 2, logo = px(l, LOGO_MM);
	struct pk_rect lr = { cx - logo / 2, cy - logo / 2, logo, logo };
	fill_round(fb, lr, logo / 4, LOGO_BG);
	pk_font_draw_centered(l->font, px(l, LOGO_TEXT_MM), fb, lr, "pk", LOGO_FG);
	for (int k = 0; k < PK_LOAD_DOTS; k++) {
		double a = 2 * M_PI * k / PK_LOAD_DOTS;
		int dx = (int)lround(cx + ring * sin(a)), dy = (int)lround(cy - ring * cos(a));
		l->dot[k] = (struct pk_rect){ dx - dot / 2, dy - dot / 2, dot, dot };
		draw_dot(l, fb, k);
	}

	pk_font_draw_centered(l->font, px(l, MARK_MM), fb, (struct pk_rect){ 0, h - px(l, MARK_H_MM), w, px(l, MARK_H_MM) },
			      "pekskal", MARK_FG);
}

int pk_load_show(struct pk_load *l, const char *name, uint32_t color, const uint32_t *icon, int iw, int ih,
		 struct pk_rect r, uint64_t now_us)
{
	if (pk_surface_alloc(l->comp, PK_SURF_LOAD, r.x, r.y, r.w, r.h))
		return -1;
	l->failed = false;
	l->phase = 0;
	l->next_at = now_us + PK_LOAD_STEP_US;
	snprintf(l->name, sizeof(l->name), "%s", name);
	l->color = color;
	l->icon = icon;
	l->iw = iw;
	l->ih = ih;
	draw(l);
	pk_surface_set_visible(l->comp, PK_SURF_LOAD, true);
	return 0;
}

int pk_load_move(struct pk_load *l, const struct pk_metrics *m, struct pk_rect r)
{
	l->m = *m;
	if (!pk_load_visible(l))
		return 0;
	bool failed = l->failed;
	if (pk_surface_alloc(l->comp, PK_SURF_LOAD, r.x, r.y, r.w, r.h)) {
		pk_load_hide(l);
		return -1;
	}
	draw(l);
	pk_surface_set_visible(l->comp, PK_SURF_LOAD, true);
	if (failed)
		pk_load_fail_text(l, l->fail);
	return 0;
}

void pk_load_fail_text(struct pk_load *l, const char *text)
{
	if (!pk_load_visible(l))
		return;
	if (text != l->fail)
		snprintf(l->fail, sizeof(l->fail), "%s", text);
	struct pk_fb *fb = pk_surface_fb(l->comp, PK_SURF_LOAD);
	struct pk_rect r = pk_rect_union(l->name_r, (struct pk_rect){ 0, l->ring_r.y, fb->w, l->ring_r.h });
	pk_fb_fill(fb, r, LOAD_BG);
	pk_font_draw_centered(l->font, px(l, FAIL_MM), fb, l->name_r, l->fail, NAME_FG);
	pk_surface_damage(l->comp, PK_SURF_LOAD, r);
	l->failed = true;
}

void pk_load_fail(struct pk_load *l, const char *name)
{
	char text[sizeof(l->fail)];
	snprintf(text, sizeof(text), "%s %s", PK_LOAD_FAIL_TEXT, name);
	pk_load_fail_text(l, text);
}

void pk_load_hide(struct pk_load *l)
{
	pk_surface_free(l->comp, PK_SURF_LOAD);
	l->failed = false;
	memset(l->owned, 0, sizeof(l->owned));
}

bool pk_load_visible(const struct pk_load *l)
{
	return l->comp->surf[PK_SURF_LOAD].visible;
}

uint64_t pk_load_deadline(const struct pk_load *l)
{
	return pk_load_visible(l) && !l->failed ? l->next_at : 0;
}

void pk_load_tick(struct pk_load *l, uint64_t now_us)
{
	if (!pk_load_deadline(l) || now_us < l->next_at)
		return;
	struct pk_fb *fb = pk_surface_fb(l->comp, PK_SURF_LOAD);
	int old = l->phase;
	l->phase = (old + 1) % PK_LOAD_DOTS;
	draw_dot(l, fb, old);
	draw_dot(l, fb, l->phase);
	pk_surface_damage(l->comp, PK_SURF_LOAD, l->dot[old]);
	pk_surface_damage(l->comp, PK_SURF_LOAD, l->dot[l->phase]);
	/* Ett steg i taget, också efter ett långt uppehåll. */
	l->next_at = now_us + PK_LOAD_STEP_US;
}

bool pk_load_touch(struct pk_load *l, const struct pk_touch_event *ev)
{
	if (ev->slot < 0 || ev->slot >= PK_TOUCH_SLOTS)
		return false;
	if (ev->type != PK_TOUCH_DOWN) {
		bool owned = l->owned[ev->slot];
		if (ev->type == PK_TOUCH_UP)
			l->owned[ev->slot] = false;
		return owned;
	}
	const struct pk_surface *s = &l->comp->surf[PK_SURF_LOAD];
	if (!s->visible || !pk_rect_contains(s->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
		return false;
	l->owned[ev->slot] = true;
	return true;
}
