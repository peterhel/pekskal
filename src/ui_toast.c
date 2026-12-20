#include "ui_toast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font.h"

#define TOAST_BG pk_rgb(0x30, 0x34, 0x3c)
#define TOAST_EDGE pk_rgb(0x60, 0x68, 0x74) /* linjen under varje list */
#define TITLE_FG pk_rgb(0xff, 0xff, 0xff)
#define TEXT_FG pk_rgb(0xc8, 0xcc, 0xd4)
#define INITIAL_FG pk_rgb(0x20, 0x20, 0x20)
#define PAD_MM 2.0
#define TITLE_MM 4.5
#define TEXT_MM 4.0

void pk_toast_init(struct pk_toast *t, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m)
{
	memset(t, 0, sizeof(*t));
	t->comp = comp;
	t->font = font;
	t->w = m->w_px;
	t->item_h = pk_mm_to_px_y(m, PK_TOAST_H_MM);
	t->pad = pk_mm_to_px_y(m, PAD_MM);
	t->icon_px = t->item_h - 2 * t->pad;
	t->title_px = pk_mm_to_px_y(m, TITLE_MM);
	t->text_px = pk_mm_to_px_y(m, TEXT_MM);
	t->move_px = pk_mm_to_px_y(m, PK_TOAST_MOVE_MM);
	t->swipe_px = pk_mm_to_px_y(m, PK_TOAST_SWIPE_MM);
	t->slot = t->slot_item = -1;
}

void pk_toast_set_on_tap(struct pk_toast *t, void (*cb)(void *data, int app), void *data)
{
	t->on_tap = cb;
	t->tap_data = data;
}

/* Hur många byte av s som ryms i w px när resten ersätts med "…" (allt om det ryms). */
static int fit(struct pk_font *f, int size_px, const char *s, int w)
{
	if (pk_font_width(f, size_px, s) <= w)
		return (int)strlen(s);
	w -= pk_font_width(f, size_px, "…");
	const char *p = s, *end = s;
	for (int x = 0;;) {
		const char *q = p;
		uint32_t cp = pk_utf8_next(&q);
		if (!cp || (x += pk_font_advance(f, size_px, cp)) > w)
			return (int)(end - s);
		end = p = q;
	}
}

/* s på en rad från x vid baslinjen y, klippt mot clip och avkortad med '…'; bold: två gånger, en
 * pixel isär (fonten har ingen fet variant). */
static void line(struct pk_toast *t, struct pk_fb *fb, struct pk_rect clip, int x, int y, int size_px,
		 const char *s, uint32_t color, bool bold)
{
	char buf[PK_TOAST_TEXT_MAX + 4];
	int n = fit(t->font, size_px, s, clip.x + clip.w - x - (bold ? 1 : 0));
	snprintf(buf, sizeof(buf), "%.*s%s", n, s, s[n] ? "…" : "");
	pk_font_draw(t->font, size_px, fb, clip, x, y, buf, color);
	if (bold)
		pk_font_draw(t->font, size_px, fb, clip, x + 1, y, buf, color);
}

static void draw_item(struct pk_toast *t, struct pk_fb *fb, int k)
{
	const struct pk_toast_item *it = &t->item[k];
	struct pk_rect r = { 0, k * t->item_h, t->w, t->item_h };
	pk_fb_fill(fb, r, TOAST_BG);
	pk_fb_fill(fb, (struct pk_rect){ 0, r.y + r.h - 1, r.w, 1 }, TOAST_EDGE);
	struct pk_rect ic = { t->pad, r.y + t->pad, t->icon_px, t->icon_px };
	if (it->icon) {
		struct pk_fb src = { it->icon, t->icon_px, t->icon_px, t->icon_px };
		pk_fb_blit(fb, ic.x, ic.y, &src, (struct pk_rect){ 0, 0, t->icon_px, t->icon_px });
	} else {
		pk_fb_fill(fb, ic, it->color);
		pk_font_draw_centered(t->font, t->icon_px / 2, fb, ic, it->initial, INITIAL_FG);
	}
	int x = ic.x + ic.w + t->pad;
	struct pk_rect clip = { x, r.y, r.w - x - t->pad, r.h - 1 };
	if (clip.w <= 0)
		return;
	int asc, desc, asc2, desc2;
	pk_font_vmetrics(t->font, t->title_px, &asc, &desc);
	pk_font_vmetrics(t->font, t->text_px, &asc2, &desc2);
	/* Två rader mitt i listen: rubriken, och texten under. */
	int top = r.y + (r.h - (asc + desc + asc2 + desc2)) / 2;
	line(t, fb, clip, x, top + asc, t->title_px, it->title, TITLE_FG, true);
	line(t, fb, clip, x, top + asc + desc + asc2, t->text_px, it->text, TEXT_FG, false);
}

/* Ytan i listernas storlek, ritad och synlig; ingen yta när inget ska synas. */
static int layout(struct pk_toast *t)
{
	if (!t->n || t->asleep) {
		pk_surface_free(t->comp, PK_SURF_TOAST);
		t->rect = (struct pk_rect){ 0, 0, 0, 0 };
		return 0;
	}
	t->rect = (struct pk_rect){ 0, 0, t->w, t->n * t->item_h };
	if (pk_surface_alloc(t->comp, PK_SURF_TOAST, t->rect.x, t->rect.y, t->rect.w, t->rect.h)) {
		t->rect = (struct pk_rect){ 0, 0, 0, 0 };
		return -1;
	}
	struct pk_fb *fb = pk_surface_fb(t->comp, PK_SURF_TOAST);
	for (int k = 0; k < t->n; k++)
		draw_item(t, fb, k);
	pk_surface_set_visible(t->comp, PK_SURF_TOAST, true);
	return 0;
}

static void drop(struct pk_toast *t, int k)
{
	free(t->item[k].icon);
	memmove(&t->item[k], &t->item[k + 1], (size_t)(t->n - k - 1) * sizeof(t->item[0]));
	t->n--;
	if (t->slot_item == k)
		t->slot_item = -1;
	else if (t->slot_item > k)
		t->slot_item--;
}

void pk_toast_finish(struct pk_toast *t)
{
	while (t->n)
		drop(t, t->n - 1);
	pk_surface_free(t->comp, PK_SURF_TOAST);
}

int pk_toast_set_metrics(struct pk_toast *t, const struct pk_metrics *m)
{
	t->w = m->w_px;
	if (!layout(t))
		return 0;
	while (t->n)
		drop(t, t->n - 1);
	return -1;
}

/* Rutans ikon (iw x ih) skalad till n x n: medelvärdet av de källpixlar som varje pixel täcker. */
static uint32_t *scale_icon(const uint32_t *src, int iw, int ih, int n)
{
	uint32_t *out = malloc((size_t)n * n * sizeof(*out));
	if (!out)
		return NULL;
	for (int y = 0; y < n; y++) {
		int y0 = y * ih / n, y1 = (y + 1) * ih / n;
		y1 = y1 > y0 ? y1 : y0 + 1;
		for (int x = 0; x < n; x++) {
			int x0 = x * iw / n, x1 = (x + 1) * iw / n;
			x1 = x1 > x0 ? x1 : x0 + 1;
			unsigned long r = 0, g = 0, b = 0, c = 0;
			for (int sy = y0; sy < y1 && sy < ih; sy++)
				for (int sx = x0; sx < x1 && sx < iw; sx++, c++) {
					uint32_t p = src[(size_t)sy * iw + sx];
					r += p >> 16 & 0xff, g += p >> 8 & 0xff, b += p & 0xff;
				}
			c = c ? c : 1;
			out[(size_t)y * n + x] = (uint32_t)(r / c) << 16 | (uint32_t)(g / c) << 8 | (uint32_t)(b / c);
		}
	}
	return out;
}

int pk_toast_push(struct pk_toast *t, int app, const char *name, uint32_t color, const uint32_t *icon, int iw,
		  int ih, const char *title, const char *text, uint64_t now_us)
{
	uint32_t *px = icon && iw > 0 && ih > 0 && t->icon_px > 0 ? scale_icon(icon, iw, ih, t->icon_px) : NULL;
	if (icon && iw > 0 && ih > 0 && t->icon_px > 0 && !px)
		return -1;
	if (t->n == PK_TOAST_MAX)
		drop(t, t->n - 1);
	memmove(&t->item[1], &t->item[0], (size_t)t->n * sizeof(t->item[0]));
	t->n++;
	if (t->slot_item >= 0)
		t->slot_item++;
	struct pk_toast_item *it = &t->item[0];
	*it = (struct pk_toast_item){ .app = app, .color = color, .icon = px,
				      .hide_at = t->asleep ? 0 : now_us + PK_TOAST_SHOW_US };
	snprintf(it->title, sizeof(it->title), "%s", title);
	snprintf(it->text, sizeof(it->text), "%s", text);
	const char *s = name;
	pk_utf8_next(&s);
	snprintf(it->initial, sizeof(it->initial), "%.*s", (int)(s - name), name);
	if (t->asleep)
		return 1;
	if (layout(t)) {
		pk_toast_finish(t);
		return -1;
	}
	return 0;
}

void pk_toast_set_asleep(struct pk_toast *t, bool asleep, uint64_t now_us)
{
	if (t->asleep == asleep)
		return;
	t->asleep = asleep;
	for (int k = t->n - 1; k >= 0; k--) {
		if (asleep && t->item[k].hide_at)
			drop(t, k); /* syntes: tas bort */
		else if (!asleep)
			t->item[k].hide_at = now_us + PK_TOAST_SHOW_US;
	}
	t->slot = t->slot_item = -1;
	if (layout(t))
		pk_toast_finish(t);
}

bool pk_toast_visible(const struct pk_toast *t)
{
	return t->comp->surf[PK_SURF_TOAST].visible;
}

bool pk_toast_touch(struct pk_toast *t, const struct pk_touch_event *ev)
{
	if (ev->type != PK_TOUCH_DOWN) {
		if (ev->slot != t->slot)
			return false;
		int k = t->slot_item;
		int dx = ev->x - t->x0, dy = ev->y - t->y0;
		if (dx * dx + dy * dy > t->move_px * t->move_px)
			t->moved = true;
		if (k >= 0 && t->y0 - ev->y >= t->swipe_px) {
			drop(t, k); /* svep uppåt */
			if (layout(t))
				pk_toast_finish(t);
		} else if (k >= 0 && ev->type == PK_TOUCH_UP && !t->moved) {
			int app = t->item[k].app;
			drop(t, k);
			if (layout(t))
				pk_toast_finish(t);
			if (t->on_tap)
				t->on_tap(t->tap_data, app);
		}
		if (ev->type == PK_TOUCH_UP)
			t->slot = t->slot_item = -1;
		return true;
	}
	if (!pk_toast_visible(t) || !pk_rect_contains(t->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
		return false;
	t->slot = ev->slot;
	t->slot_item = (ev->y - t->rect.y) / t->item_h;
	t->x0 = ev->x;
	t->y0 = ev->y;
	t->moved = false;
	return true;
}

uint64_t pk_toast_deadline(const struct pk_toast *t)
{
	uint64_t d = 0;
	for (int k = 0; k < t->n; k++)
		if (t->item[k].hide_at && (!d || t->item[k].hide_at < d))
			d = t->item[k].hide_at;
	return d;
}

void pk_toast_tick(struct pk_toast *t, uint64_t now_us)
{
	bool gone = false;
	for (int k = t->n - 1; k >= 0; k--)
		if (t->item[k].hide_at && now_us >= t->item[k].hide_at) {
			drop(t, k);
			gone = true;
		}
	if (gone && layout(t))
		pk_toast_finish(t);
}
