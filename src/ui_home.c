#include "ui_home.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font.h"
#include "icon.h"
#include "kbd.h"
#include "wifi.h"

#define HOME_BG pk_rgb(0x20, 0x30, 0x48)
#define LINE_BG pk_rgb(0xf4, 0xf4, 0xf0)
#define LINE_FG pk_rgb(0x10, 0x10, 0x10)
#define LABEL_FG pk_rgb(0xf4, 0xf4, 0xf0)
#define TILE_FG pk_rgb(0x20, 0x20, 0x20)
#define TILE_PRESSED pk_rgb(0x80, 0xb0, 0xe0)
#define TILE_CLOSING pk_rgb(0x90, 0x90, 0x90)
#define LINE_H_MM 12.0
#define TEXT_MM 5.0
#define LABEL_TEXT_MM 3.0
#define INITIAL_MM 8.0
#define MARK_MM 3.0
#define MARK_EDGE_MM 0.4 /* ljus kant runt kör-markeringen över en ikon */
#define UNREAD_MM 4.5   /* olästa: rött fält i rutans övre vänstra hörn */
#define UNREAD_TEXT_MM 3.0
#define UNREAD_BG pk_rgb(0xd0, 0x10, 0x10)
#define UNREAD_FG pk_rgb(0xff, 0xff, 0xff)
#define ICON_RADIUS_MM 2.5
#define MARGIN_MM 4.0
#define HEAD_TEXT_MM 3.5
#define HEAD_FG pk_rgb(0x90, 0xa4, 0xc0) /* rubrikerna: diskret mot HOME_BG */
#define BAT_LOW_FG pk_rgb(0xd0, 0x10, 0x10)
#define BAT_BOLT pk_rgb(0x20, 0x90, 0x30)
#define LAB_FG pk_rgb(0xc8, 0x6a, 0x10) /* labblägets 'L' */
#define WIFI_WARN pk_rgb(0xd0, 0x98, 0x00) /* gul, men syns mot LINE_BG */
#define WIFI_FIX pk_rgb(0x20, 0x60, 0xc0)
#define WIFI_DOWN pk_rgb(0xd0, 0x10, 0x10)
#define WIFI_DIM pk_rgb(0xc0, 0xc0, 0xb8) /* bågar som signalen inte når */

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

/* Triangeln (ax, ay), (bx, by), (cx, cy), radvis: mellan kanternas skärningar på varje rad. */
static void fill_triangle(struct pk_fb *fb, double ax, double ay, double bx, double by, double cx, double cy,
			  uint32_t color)
{
	double p[3][2] = { { ax, ay }, { bx, by }, { cx, cy } };
	int y0 = (int)fmin(ay, fmin(by, cy)), y1 = (int)fmax(ay, fmax(by, cy));
	for (int y = y0; y <= y1; y++) {
		double yc = y + 0.5, lo = 1e9, hi = -1e9;
		for (int e = 0; e < 3; e++) {
			double *u = p[e], *v = p[(e + 1) % 3];
			if ((yc < u[1]) == (yc < v[1])) /* raden skär inte kanten */
				continue;
			double x = u[0] + (yc - u[1]) * (v[0] - u[0]) / (v[1] - u[1]);
			lo = fmin(lo, x);
			hi = fmax(hi, x);
		}
		if (hi >= lo)
			pk_fb_fill(fb, (struct pk_rect){ (int)lo, y, (int)(hi - lo) + 1, 1 }, color);
	}
}

/* Blixten i rutan (x, y, w, h): två trianglar som möts på mitten. */
static void draw_bolt(struct pk_fb *fb, int x, int y, int w, int h, uint32_t color)
{
	fill_triangle(fb, x + w * 0.65, y, x + w * 0.05, y + h * 0.6, x + w * 0.6, y + h * 0.6, color);
	fill_triangle(fb, x + w * 0.4, y + h * 0.4, x + w * 0.95, y + h * 0.4, x + w * 0.35, y + h, color);
}

/* Skölden i rutan (x, y, w, h): rak överkant, sidorna ned till en spets mitt under. */
static void draw_shield(struct pk_fb *fb, int x, int y, int w, int h, uint32_t color)
{
	pk_fb_fill(fb, (struct pk_rect){ x, y, w, h / 2 }, color);
	fill_triangle(fb, x, y + h * 0.5, x + w, y + h * 0.5, x + w * 0.5, y + h, color);
}

/* Batteriet liggande: ram, knopp till höger, fyllt efter nivån; blixten (eller skölden) till
 * vänster om det laddar. */
static void draw_battery(struct pk_home *h, struct pk_fb *fb)
{
	struct pk_rect b = h->bat;
	uint32_t fg = h->bat_low ? BAT_LOW_FG : LINE_FG;
	int pad = pk_mm_to_px_x(&h->m, 1.0), s = h->text_px * 3 / 4, e = s / 12 > 1 ? s / 12 : 1;
	int x = b.x + pad, cy = b.y + b.h / 2;
	if (h->bat_guard) {
		draw_shield(fb, x, cy - s / 2, s / 2, s, BAT_BOLT);
		x += s / 2 + pad / 2;
	} else if (h->bat_charging) {
		draw_bolt(fb, x, cy - s / 2, s / 2, s, BAT_BOLT);
		x += s / 2 + pad / 2;
	}
	struct pk_rect body = { x, cy - s / 3, s, 2 * (s / 3) };
	pk_fb_fill(fb, body, fg);
	pk_fb_fill(fb, (struct pk_rect){ body.x + e, body.y + e, body.w - 2 * e, body.h - 2 * e }, LINE_BG);
	pk_fb_fill(fb, (struct pk_rect){ body.x + body.w, cy - body.h / 4, 2 * e, body.h / 2 }, fg);
	int inner = body.w - 4 * e, pct = h->bat_pct > 100 ? 100 : h->bat_pct;
	pk_fb_fill(fb, (struct pk_rect){ body.x + 2 * e, body.y + 2 * e, inner * pct / 100, body.h - 4 * e }, fg);
	char t[16];
	snprintf(t, sizeof(t), "%s%d %%", h->bat_est ? "~" : "", h->bat_pct);
	x = body.x + body.w + 2 * e + pad;
	pk_font_draw(h->font, h->text_px, fb, b, x, baseline(h, h->text_px, b), t, fg);
}

/* Bågarna som lyser för signalen: 3 utan känd signal. */
static int wifi_bars(int dbm)
{
	return !dbm || dbm >= -60 ? 3 : dbm >= -70 ? 2 : 1;
}

/*
 * Wifisymbolen i h->wifi_r: en punkt och tre bågar i en kvartscirkel med spetsen nedåt, s px hög.
 * Återansluter: stegets nummer till höger. Nere: ett streck snett över.
 */
static void draw_wifi(struct pk_home *h, struct pk_fb *fb)
{
	static const double band[4][2] = { { 0, 0.2 }, { 0.36, 0.5 }, { 0.62, 0.76 }, { 0.88, 1.0 } };
	struct pk_rect r = h->wifi_r;
	int look = h->wifi_look, s = h->text_px * 9 / 10;
	uint32_t fg = look == PK_WIFI_LOOK_WARN ? WIFI_WARN : look == PK_WIFI_LOOK_FIXING ? WIFI_FIX
		    : look == PK_WIFI_LOOK_DOWN ? WIFI_DOWN : LINE_FG;
	int lit = look == PK_WIFI_LOOK_OK ? wifi_bars(h->wifi_dbm) : 3;
	bool digit = look == PK_WIFI_LOOK_FIXING && h->wifi_step >= PK_WIFI_STEP_CONNECT && h->wifi_step <= PK_WIFI_STEP_MODULE;
	double rad = s;
	int half = (int)(rad * 0.7072) + 1, dw = digit ? s / 2 : 0;
	int cx = r.x + (r.w - dw) / 2, by = r.y + (r.h + s) / 2;
	for (int y = by - s; y < by; y++)
		for (int x = cx - half; x <= cx + half; x++) {
			double dx = x + 0.5 - cx, dy = by - (y + 0.5), d = sqrt(dx * dx + dy * dy) / rad;
			if (fabs(dx) > dy)
				continue;
			for (int b = 0; b < 4; b++)
				if (d >= band[b][0] && d <= band[b][1])
					pk_fb_fill(fb, (struct pk_rect){ x, y, 1, 1 }, b <= lit ? fg : WIFI_DIM);
		}
	if (look == PK_WIFI_LOOK_DOWN) {
		/* Strecket från nedre vänstra till övre högra hörnet, s / 8 px tjockt. */
		int t = s / 8 > 2 ? s / 8 : 2;
		for (int i = 0; i < s; i++)
			pk_fb_fill(fb, (struct pk_rect){ cx - half + i * 2 * half / s - t / 2, by - 1 - i, t, 1 }, fg);
	}
	if (digit) {
		char t[2] = { (char)('0' + h->wifi_step), 0 };
		int px = h->text_px * 2 / 3;
		pk_font_draw(h->font, px, fb, r, cx + half + 1, by, t, fg);
	}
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
		if (h->bat_pct >= 0) {
			h->bat.x = clip.x + clip.w - h->bat.w;
			clip.w -= h->bat.w;
			draw_battery(h, fb);
		}
		if (h->wifi_look >= 0) {
			int w = pk_mm_to_px_x(&h->m, PK_HOME_WIFI_MM);
			h->wifi_r = (struct pk_rect){ clip.x + clip.w - w, h->line.y, w, h->line.h };
			clip.w -= w;
			draw_wifi(h, fb);
		}
		if (h->lab) {
			int w = pk_mm_to_px_x(&h->m, PK_HOME_LAB_MM);
			h->lab_r = (struct pk_rect){ clip.x + clip.w - w, h->line.y, w, h->line.h };
			clip.w -= w;
			pk_font_draw_centered(h->font, h->text_px, fb, h->lab_r, "L", LAB_FG);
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

/* Innehållets koordinater till ytans. */
static struct pk_rect to_surf(const struct pk_home *h, struct pk_rect r)
{
	r.y += h->view.y - h->scroll;
	return r;
}

static void fill_clip(struct pk_fb *fb, struct pk_rect r, struct pk_rect clip, uint32_t color)
{
	pk_fb_fill(fb, pk_rect_intersect(r, clip), color);
}

/* Texten centrerad i r, klippt mot clip. */
static void text_clip(struct pk_home *h, int size_px, struct pk_fb *fb, struct pk_rect r, struct pk_rect clip,
		      const char *s, uint32_t color)
{
	struct pk_rect c = pk_rect_intersect(r, clip);
	if (pk_rect_empty(c))
		return;
	int x = r.x + (r.w - pk_font_width(h->font, size_px, s)) / 2;
	pk_font_draw(h->font, size_px, fb, c, x, baseline(h, size_px, r), s, color);
}

/* En ruta (r.w x r.h ur px) i r, bara det som ligger i clip. */
static void blit_clip(struct pk_fb *fb, struct pk_rect r, uint32_t *px, struct pk_rect clip)
{
	struct pk_rect d = pk_rect_intersect(r, clip);
	if (pk_rect_empty(d))
		return;
	struct pk_fb src = { px, r.w, r.h, r.w };
	pk_fb_blit(fb, d.x, d.y, &src, (struct pk_rect){ d.x - r.x, d.y - r.y, d.w, d.h });
}

/* Rutan k (bakgrund, ikon eller bokstav, markeringen, namnet), bara inom clip (ytans koordinater). */
static void draw_item(struct pk_home *h, struct pk_fb *fb, int k, struct pk_rect clip)
{
	const struct pk_home_item *it = &h->item[k];
	struct pk_home_tile *t = &h->tile[it->tile];
	struct pk_rect r = to_surf(h, it->r), label = to_surf(h, it->label);
	bool pressed = k == h->pressed;
	uint32_t bg = t->closing ? TILE_CLOSING : pressed ? TILE_PRESSED : t->color;
	fill_clip(fb, r, clip, bg);
	fill_clip(fb, label, clip, HOME_BG);
	uint32_t *px = it->big ? t->icon_big : t->icon;
	bool icon = px && !t->closing && !pressed;
	if (icon) {
		blit_clip(fb, r, px, clip);
	} else {
		char initial[8];
		snprintf(initial, sizeof(initial), "%s", "×");
		if (!t->closing) {
			const char *s = t->name;
			pk_utf8_next(&s);
			snprintf(initial, sizeof(initial), "%.*s", (int)(s - t->name), t->name);
		}
		text_clip(h, it->big ? h->initial_big_px : h->initial_px, fb, r, clip, initial, TILE_FG);
	}
	if (t->running) {
		int mw = pk_mm_to_px_x(&h->m, MARK_MM), mh = pk_mm_to_px_y(&h->m, MARK_MM);
		int pad = mw / 2;
		struct pk_rect mark = { r.x + r.w - mw - pad, r.y + pad, mw, mh };
		/* Över en ikon får markeringen en ljus kant så att den syns på mörka bilder. */
		if (icon) {
			int e = pk_mm_to_px_x(&h->m, MARK_EDGE_MM);
			e = e < 1 ? 1 : e;
			fill_clip(fb, (struct pk_rect){ mark.x - e, mark.y - e, mark.w + 2 * e, mark.h + 2 * e }, clip, LABEL_FG);
		}
		fill_clip(fb, mark, clip, TILE_FG);
	}
	if (t->unread > 0) {
		/* Olästa notiser: antalet (9+ över nio) i rött, med ljus kant som kör-markeringen. */
		char num[8];
		snprintf(num, sizeof(num), t->unread > 9 ? "9+" : "%d", t->unread);
		int bw = pk_mm_to_px_x(&h->m, UNREAD_MM), bh = pk_mm_to_px_y(&h->m, UNREAD_MM);
		int tp = pk_mm_to_px_y(&h->m, UNREAD_TEXT_MM), e = pk_mm_to_px_x(&h->m, MARK_EDGE_MM);
		int tw = pk_font_width(h->font, tp, num) + bw / 2;
		bw = tw > bw ? tw : bw;
		e = e < 1 ? 1 : e;
		struct pk_rect b = { r.x + e, r.y + e, bw, bh };
		fill_clip(fb, (struct pk_rect){ b.x - e, b.y - e, b.w + 2 * e, b.h + 2 * e }, clip, LABEL_FG);
		fill_clip(fb, b, clip, UNREAD_BG);
		text_clip(h, tp, fb, b, clip, num, UNREAD_FG);
	}
	char name[PK_HOME_NAME_MAX + 4];
	int n = fit(h, h->label_px, t->name, label.w);
	snprintf(name, sizeof(name), "%.*s%s", n, t->name, t->name[n] ? "…" : "");
	text_clip(h, h->label_px, fb, label, clip, name, LABEL_FG);
}

static bool meets(struct pk_rect a, struct pk_rect b)
{
	return !pk_rect_empty(pk_rect_intersect(a, b));
}

/* Rita om clip (ytans koordinater, inom vyn): bakgrund, rubriker och rutor som når in i den. */
static void repaint(struct pk_home *h, struct pk_rect clip)
{
	clip = pk_rect_intersect(clip, h->view);
	if (pk_rect_empty(clip))
		return;
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	pk_fb_fill(fb, clip, HOME_BG);
	for (int i = 0; i < h->nheads; i++) {
		struct pk_rect r = to_surf(h, h->head[i].r);
		if (!meets(r, clip))
			continue;
		int asc, desc;
		pk_font_vmetrics(h->font, h->head_px, &asc, &desc);
		pk_font_draw(h->font, h->head_px, fb, pk_rect_intersect(r, clip), r.x, r.y + r.h - desc - 1,
			     h->head[i].text, HEAD_FG);
	}
	for (int k = 0; k < h->nitems; k++)
		if (meets(to_surf(h, pk_rect_union(h->item[k].r, h->item[k].label)), clip))
			draw_item(h, fb, k, clip);
	pk_surface_damage(h->comp, PK_SURF_BG, clip);
}

/* Där ruta i syns (alla ställen). */
static void redraw_tile(struct pk_home *h, int i)
{
	for (int k = 0; k < h->nitems; k++)
		if (h->item[k].tile == i)
			repaint(h, to_surf(h, pk_rect_union(h->item[k].r, h->item[k].label)));
}

void pk_home_cat_title(const char *cat, char *out, size_t size)
{
	snprintf(out, size, "%s", cat[0] ? cat : PK_HOME_OTHER);
	unsigned char *u = (unsigned char *)out;
	if (u[0] >= 'a' && u[0] <= 'z')
		u[0] -= 0x20;
	else if (u[0] == 0xc3 && u[1] >= 0xa0 && u[1] <= 0xbe && u[1] != 0xb7)
		u[1] -= 0x20;
}

static int mm_x(const struct pk_home *h, double mm)
{
	return pk_mm_to_px_x(&h->m, mm);
}

static int mm_y(const struct pk_home *h, double mm)
{
	return pk_mm_to_px_y(&h->m, mm);
}

/* Lagd ut: rubriken på y_mm, följd av rutorna i ett rutnät med cols kolumner från x0 (mm), högst
 * max rutor. y_mm flyttas förbi sektionen. */
static void section(struct pk_home *h, const char *title, const int *tiles, int n, bool big, bool cat,
		    int cols, double x0, int max, double *y_mm)
{
	const double t = big ? PK_HOME_BIG_MM : PK_HOME_TILE_MM, l = PK_HOME_LABEL_MM, g = PK_HOME_GAP_MM;
	if (n > max)
		n = max;
	if (!n || cols < 1 || h->nheads == PK_HOME_HEADS_MAX)
		return;
	struct pk_home_head *hd = &h->head[h->nheads++];
	snprintf(hd->text, sizeof(hd->text), "%s", title);
	int x = mm_x(h, x0);
	int top = mm_y(h, *y_mm);
	hd->r = (struct pk_rect){ x, top, h->view.w - 2 * x, mm_y(h, *y_mm + PK_HOME_HEAD_MM) - top };
	*y_mm += PK_HOME_HEAD_MM;
	for (int j = 0; j < n && h->nitems < PK_HOME_ITEMS_MAX; j++) {
		double xm = x0 + (j % cols) * (t + g), ym = *y_mm + (j / cols) * (t + l + g);
		struct pk_home_item *it = &h->item[h->nitems++];
		it->tile = tiles[j];
		it->big = big;
		it->cat = cat;
		it->r = (struct pk_rect){ mm_x(h, xm), mm_y(h, ym), big ? h->big_w : h->tile_w, big ? h->big_h : h->tile_h };
		/* Namnet får bredden av rutan plus halva mellanrummet på var sida. */
		int lx = mm_x(h, xm - g / 2);
		it->label = (struct pk_rect){ lx, it->r.y + it->r.h, mm_x(h, xm + t + g / 2) - lx, mm_y(h, l) };
	}
	*y_mm += ((n + cols - 1) / cols) * (t + l + g);
}

static int columns(const struct pk_home *h, double t)
{
	return (int)((h->m.w_mm - 2 * PK_HOME_MARGIN_MM + PK_HOME_GAP_MM) / (t + PK_HOME_GAP_MM));
}

static double first_x(const struct pk_home *h, double t, int cols)
{
	return (h->m.w_mm - (cols * t + (cols - 1) * PK_HOME_GAP_MM)) / 2;
}

/* Rutornas läge i sin kategori, i ytans koordinater (efter layout och rullning). */
static void place_tiles(struct pk_home *h)
{
	for (int i = 0; i < PK_HOME_TILES_MAX; i++)
		h->tile[i].r = h->tile[i].label = (struct pk_rect){ 0, 0, 0, 0 };
	for (int k = 0; k < h->nitems; k++) {
		if (!h->item[k].cat)
			continue;
		struct pk_home_tile *t = &h->tile[h->item[k].tile];
		t->r = to_surf(h, h->item[k].r);
		t->label = to_surf(h, h->item[k].label);
	}
}

/* Dashboarden ur rutornas tillstånd: sektionerna, rubrikerna och innehållets höjd. */
static void layout(struct pk_home *h)
{
	/* De stora rutorna i samma bredd som rutnätet, från samma vänsterkant. */
	int cols = columns(h, PK_HOME_TILE_MM);
	double x0 = first_x(h, PK_HOME_TILE_MM, cols), g = PK_HOME_GAP_MM;
	int cols_big = (int)((cols * PK_HOME_TILE_MM + cols * g) / (PK_HOME_BIG_MM + g));
	double y = PK_HOME_MARGIN_MM;
	int list[PK_HOME_TILES_MAX], n = 0;
	h->nitems = h->nheads = 0;
	for (int i = 0; i < PK_HOME_TILES_MAX; i++)
		if (h->tile[i].used && h->tile[i].running)
			list[n++] = i;
	section(h, PK_HOME_RUNNING, list, n, true, false, cols_big, x0, cols_big, &y);
	n = 0;
	for (int j = 0; j < h->nrecent; j++) {
		const struct pk_home_tile *t = &h->tile[h->recent[j]];
		if (t->used && !t->running)
			list[n++] = h->recent[j];
	}
	section(h, PK_HOME_RECENT, list, n, false, false, cols, x0, cols < PK_HOME_RECENT_MAX ? cols : PK_HOME_RECENT_MAX, &y);
	/* Kategorierna i den ordning de först förekommer, Övrigt sist. */
	char title[PK_HOME_TILES_MAX][PK_HOME_NAME_MAX], done[PK_HOME_TILES_MAX] = { 0 };
	for (int i = 0; i < PK_HOME_TILES_MAX; i++)
		pk_home_cat_title(h->tile[i].cat, title[i], sizeof(title[i]));
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < PK_HOME_TILES_MAX; i++) {
			if (!h->tile[i].used || done[i] || (pass == 0) == !strcmp(title[i], PK_HOME_OTHER))
				continue;
			n = 0;
			for (int j = i; j < PK_HOME_TILES_MAX; j++) {
				if (h->tile[j].used && !done[j] && !strcmp(title[j], title[i])) {
					list[n++] = j;
					done[j] = 1;
				}
			}
			section(h, title[i], list, n, false, true, cols, x0, PK_HOME_TILES_MAX, &y);
		}
	}
	h->content_h = mm_y(h, y - PK_HOME_GAP_MM + PK_HOME_MARGIN_MM);
	if (h->scroll > pk_home_scroll_max(h))
		h->scroll = pk_home_scroll_max(h);
	h->pressed = -1; /* rutornas index har kanske bytt plats */
	place_tiles(h);
}

/* Lägg ut igen; har något flyttats ritas hela vyn om. true om den ritades om. */
static bool relayout(struct pk_home *h, bool force)
{
	int nitems = h->nitems, nheads = h->nheads, scroll = h->scroll, content_h = h->content_h;
	struct pk_home_item item[PK_HOME_ITEMS_MAX];
	struct pk_home_head head[PK_HOME_HEADS_MAX];
	memcpy(item, h->item, sizeof(item[0]) * nitems);
	memcpy(head, h->head, sizeof(head[0]) * nheads);
	layout(h);
	if (!force && nitems == h->nitems && nheads == h->nheads && scroll == h->scroll &&
	    content_h == h->content_h && !memcmp(item, h->item, sizeof(item[0]) * nitems) &&
	    !memcmp(head, h->head, sizeof(head[0]) * nheads))
		return false;
	repaint(h, h->view);
	return true;
}

int pk_home_scroll_max(const struct pk_home *h)
{
	int max = h->content_h - h->view.h;
	return max > 0 ? max : 0;
}

void pk_home_scroll_to(struct pk_home *h, int y)
{
	int max = pk_home_scroll_max(h);
	y = y < 0 ? 0 : y > max ? max : y;
	int dy = y - h->scroll;
	if (!dy)
		return;
	h->scroll = y;
	place_tiles(h);
	struct pk_rect v = h->view;
	int d = dy < 0 ? -dy : dy;
	if (d >= v.h) {
		repaint(h, v);
		return;
	}
	/* Vyn är ytans hela bredd: raderna ligger i ett stycke och flyttas med en memmove. Sedan
	 * ritas bara remsan som blev synlig. */
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	size_t row = (size_t)fb->stride * sizeof(uint32_t);
	if (dy > 0)
		memmove(pk_fb_at(fb, 0, v.y), pk_fb_at(fb, 0, v.y + d), row * (v.h - d));
	else
		memmove(pk_fb_at(fb, 0, v.y + d), pk_fb_at(fb, 0, v.y), row * (v.h - d));
	repaint(h, (struct pk_rect){ v.x, dy > 0 ? v.y + v.h - d : v.y, v.w, d });
	pk_surface_damage(h->comp, PK_SURF_BG, v);
}

static void set_view(struct pk_home *h, int bottom)
{
	int top = h->line.y + h->line.h;
	h->view = (struct pk_rect){ 0, top, h->m.w_px, bottom > top ? bottom - top : 0 };
}

/* Textradens zoner ur måtten. */
static void line_rects(struct pk_home *h)
{
	const struct pk_metrics *m = &h->m;
	h->line = pk_mm_rect(m, 0, 0, m->w_mm, LINE_H_MM);
	h->close = pk_mm_rect(m, m->w_mm - PK_HOME_CLOSE_MM, 0, PK_HOME_CLOSE_MM, LINE_H_MM);
	h->vol = pk_mm_rect(m, m->w_mm - PK_HOME_VOL_MM, 0, PK_HOME_VOL_MM, LINE_H_MM);
	h->bat = pk_mm_rect(m, m->w_mm - PK_HOME_VOL_MM - PK_HOME_BAT_MM, 0, PK_HOME_BAT_MM, LINE_H_MM);
	h->lab_r = h->wifi_r = (struct pk_rect){ 0, 0, 0, 0 };
}

static int kbd_top(const struct pk_metrics *m)
{
	return pk_mm_rect(m, 0, m->h_mm - PK_KBD_H_MM, m->w_mm, PK_KBD_H_MM).y;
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
	h->initial_big_px = pk_mm_to_px_y(m, INITIAL_MM * PK_HOME_BIG_MM / PK_HOME_TILE_MM);
	h->head_px = pk_mm_to_px_y(m, HEAD_TEXT_MM);
	h->tile_w = pk_mm_to_px_x(m, PK_HOME_TILE_MM);
	h->tile_h = pk_mm_to_px_y(m, PK_HOME_TILE_MM);
	h->big_w = pk_mm_to_px_x(m, PK_HOME_BIG_MM);
	h->big_h = pk_mm_to_px_y(m, PK_HOME_BIG_MM);
	h->drag_px = pk_mm_to_px_y(m, PK_HOME_DRAG_MM);
	h->finger = h->pressed = -1;
	h->vol_pct = -1;
	h->bat_pct = -1;
	h->wifi_look = -1;
	line_rects(h);
	set_view(h, kbd_top(m));
	/* Minst en rad rutor ska rymmas ovanför tangentbordet, annars är panelen för liten. */
	bool fits = columns(h, PK_HOME_TILE_MM) >= 1 &&
		    h->view.h >= mm_y(h, PK_HOME_MARGIN_MM + PK_HOME_TILE_MM + PK_HOME_LABEL_MM);
	h->ntiles = fits ? PK_HOME_TILES_MAX : 0;
	if (pk_surface_alloc(comp, PK_SURF_BG, 0, 0, m->w_px, m->h_px))
		return -1;
	struct pk_fb *fb = pk_surface_fb(comp, PK_SURF_BG);
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, fb->w, fb->h }, HOME_BG);
	pk_surface_set_visible(comp, PK_SURF_BG, true);
	draw_line(h);
	layout(h);
	return 0;
}

int pk_home_set_metrics(struct pk_home *h, const struct pk_metrics *m)
{
	/* Vyn till skärmens kant om den gick dit, annars till tangentbordet. */
	bool to_edge = h->view.y + h->view.h >= h->m.h_px;
	bool vis = h->comp->surf[PK_SURF_BG].visible;
	h->m = *m;
	h->finger = h->pressed = -1;
	h->dragging = false;
	line_rects(h);
	set_view(h, to_edge ? m->h_px : kbd_top(m));
	if (pk_surface_alloc(h->comp, PK_SURF_BG, 0, 0, m->w_px, m->h_px))
		return -1;
	struct pk_fb *fb = pk_surface_fb(h->comp, PK_SURF_BG);
	pk_fb_fill(fb, (struct pk_rect){ 0, 0, fb->w, fb->h }, HOME_BG);
	pk_surface_set_visible(h->comp, PK_SURF_BG, vis);
	draw_line(h);
	relayout(h, true);
	return 0;
}

void pk_home_set_bottom(struct pk_home *h, int y)
{
	struct pk_rect old = h->view;
	set_view(h, y);
	if (old.h == h->view.h)
		return;
	/* Det som inte längre är vy (under tangentbordet) får bakgrunden. */
	if (old.h > h->view.h) {
		struct pk_rect gone = { 0, h->view.y + h->view.h, h->m.w_px, old.h - h->view.h };
		pk_fb_fill(pk_surface_fb(h->comp, PK_SURF_BG), gone, HOME_BG);
		pk_surface_damage(h->comp, PK_SURF_BG, gone);
	}
	relayout(h, true);
}

void pk_home_set_recent(struct pk_home *h, const int *tiles, int n)
{
	int list[PK_HOME_TILES_MAX], k = 0;
	for (int j = 0; j < n && k < PK_HOME_TILES_MAX; j++)
		if (tiles[j] >= 0 && tiles[j] < PK_HOME_TILES_MAX)
			list[k++] = tiles[j];
	if (k == h->nrecent && !memcmp(h->recent, list, sizeof(int) * k))
		return;
	memcpy(h->recent, list, sizeof(int) * k);
	h->nrecent = k;
	relayout(h, false);
}

void pk_home_set_tile_cat(struct pk_home *h, int i, const char *cat)
{
	if (i < 0 || i >= h->ntiles)
		return;
	if (!strcmp(h->tile[i].cat, cat ? cat : ""))
		return;
	snprintf(h->tile[i].cat, sizeof(h->tile[i].cat), "%s", cat ? cat : "");
	relayout(h, false);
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
	free(t->icon_big);
	t->icon = t->icon_big = NULL;
	t->used = name != NULL;
	snprintf(t->name, sizeof(t->name), "%s", name ? name : "");
	if (!name)
		t->cat[0] = 0;
	t->color = color;
	t->running = t->closing = false;
	t->unread = 0;
	if (!relayout(h, false))
		redraw_tile(h, i);
}

int pk_home_set_tile_icon(struct pk_home *h, int i, const char *icon, FILE *err)
{
	if (i < 0 || i >= h->ntiles || !h->tile[i].used)
		return -1;
	struct pk_home_tile *t = &h->tile[i];
	char path[512];
	if (pk_icon_find(icon, PK_ICON_ROOT, path, sizeof(path), err))
		return -1;
	uint32_t *px = malloc((size_t)h->tile_w * h->tile_h * sizeof(*px));
	uint32_t *big = malloc((size_t)h->big_w * h->big_h * sizeof(*big));
	int radius = pk_mm_to_px_x(&h->m, ICON_RADIUS_MM);
	if (!px || !big || pk_icon_load(path, h->tile_w, h->tile_h, t->color, radius, HOME_BG, px, err) ||
	    pk_icon_load(path, h->big_w, h->big_h, t->color, radius, HOME_BG, big, err)) {
		if ((!px || !big) && err)
			fprintf(err, "pekskal: ikon %s: slut på minne, rutan får en bokstav\n", icon);
		free(px);
		free(big);
		return -1;
	}
	free(t->icon);
	free(t->icon_big);
	t->icon = px;
	t->icon_big = big;
	redraw_tile(h, i);
	return 0;
}

void pk_home_finish(struct pk_home *h)
{
	for (int i = 0; i < PK_HOME_TILES_MAX; i++) {
		free(h->tile[i].icon);
		free(h->tile[i].icon_big);
		h->tile[i].icon = h->tile[i].icon_big = NULL;
	}
}

void pk_home_set_tile_state(struct pk_home *h, int i, bool running, bool closing)
{
	if (i < 0 || i >= h->ntiles)
		return;
	struct pk_home_tile *t = &h->tile[i];
	if (t->running == running && t->closing == closing)
		return;
	bool moved = t->running != running;
	t->running = running;
	t->closing = closing;
	/* Börjar eller slutar den köra flyttar den till eller från 'Spelas just nu'. */
	if (!moved || !relayout(h, false))
		redraw_tile(h, i);
}

void pk_home_set_tile_unread(struct pk_home *h, int i, int n)
{
	if (i < 0 || i >= h->ntiles || !h->tile[i].used || h->tile[i].unread == (n < 0 ? 0 : n))
		return;
	h->tile[i].unread = n < 0 ? 0 : n;
	redraw_tile(h, i);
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

void pk_home_set_battery(struct pk_home *h, int pct, bool est, bool charging, bool low)
{
	if (pct < 0)
		pct = -1;
	if (h->bat_pct == pct && h->bat_est == est && h->bat_charging == charging && h->bat_low == low)
		return;
	h->bat_pct = pct;
	h->bat_est = est;
	h->bat_charging = charging;
	h->bat_low = low;
	if (!h->app_shown)
		draw_line(h);
}

void pk_home_set_battery_guard(struct pk_home *h, bool on)
{
	if (h->bat_guard == on)
		return;
	h->bat_guard = on;
	if (!h->app_shown && h->bat_pct >= 0)
		draw_line(h);
}

void pk_home_set_lab(struct pk_home *h, bool on)
{
	if (h->lab == on)
		return;
	h->lab = on;
	if (!h->app_shown)
		draw_line(h);
}

void pk_home_set_wifi(struct pk_home *h, int look, int step, int dbm)
{
	if (look < 0)
		look = -1;
	if (h->wifi_look == look && h->wifi_step == step && wifi_bars(h->wifi_dbm) == wifi_bars(dbm))
		return;
	h->wifi_look = look;
	h->wifi_step = step;
	h->wifi_dbm = dbm;
	if (!h->app_shown)
		draw_line(h);
}

void pk_home_set_on_wifi(struct pk_home *h, void (*cb)(void *data), void *data)
{
	h->on_wifi = cb;
	h->wifi_data = data;
}

void pk_home_set_on_volume(struct pk_home *h, void (*cb)(void *data), void *data)
{
	h->on_volume = cb;
	h->vol_data = data;
}

/* Släpp rutan som fingret trycker på (ritas som vanligt igen). */
static void unpress(struct pk_home *h)
{
	int k = h->pressed;
	h->pressed = -1;
	if (k >= 0)
		repaint(h, to_surf(h, h->item[k].r));
}

static void cancel_finger(struct pk_home *h)
{
	unpress(h);
	h->finger = -1;
	h->dragging = false;
}

void pk_home_set_app_shown(struct pk_home *h, const char *name)
{
	if (h->app_shown == (name != NULL) && (!name || !strcmp(h->app_name, name)))
		return;
	h->app_shown = name != NULL;
	snprintf(h->app_name, sizeof(h->app_name), "%s", name ? name : "");
	draw_line(h);
	/* Fingret på hemmet får inte sitt UP när appen täcker det. */
	if (h->app_shown)
		cancel_finger(h);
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

static int hit(const struct pk_home *h, int x, int y)
{
	struct pk_rect pt = { x, y - h->view.y + h->scroll, 1, 1 };
	if (!pk_rect_contains(h->view, (struct pk_rect){ x, y, 1, 1 }))
		return -1;
	for (int k = 0; k < h->nitems; k++)
		if (h->tile[h->item[k].tile].used && pk_rect_contains(pk_rect_union(h->item[k].r, h->item[k].label), pt))
			return k;
	return -1;
}

static void activate(struct pk_home *h, int k)
{
	if (h->on_app)
		h->on_app(h->app_data, h->item[k].tile);
}

bool pk_home_touch(struct pk_home *h, const struct pk_touch_event *ev)
{
	if (ev->type != PK_TOUCH_DOWN) {
		if (ev->slot != h->finger)
			return false;
		int dx = ev->x - h->finger_x0, dy = ev->y - h->finger_y0;
		if (ev->type == PK_TOUCH_UP) {
			int k = h->pressed;
			bool tap = !h->dragging;
			cancel_finger(h);
			if (tap && k >= 0)
				activate(h, k);
			return true;
		}
		if (!h->dragging && (abs(dx) > h->drag_px || abs(dy) > h->drag_px)) {
			h->dragging = true;
			unpress(h);
		}
		if (h->dragging)
			pk_home_scroll_to(h, h->finger_scroll0 - dy);
		return true;
	}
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
	if (!h->app_shown && h->wifi_look >= 0 && pk_rect_contains(h->wifi_r, pt)) {
		if (h->on_wifi)
			h->on_wifi(h->wifi_data);
		return true;
	}
	/* Ett nytt finger tar över: ett gammalt som aldrig fick sitt UP ska inte låsa hemmet. */
	cancel_finger(h);
	if (!pk_rect_contains(h->view, pt))
		return false;
	int k = hit(h, ev->x, ev->y);
	if (!pk_home_scroll_max(h)) {
		/* Allt ryms: trycket verkar direkt, som förut. */
		if (k < 0)
			return false;
		activate(h, k);
		return true;
	}
	h->finger = ev->slot;
	h->finger_x0 = ev->x;
	h->finger_y0 = ev->y;
	h->finger_scroll0 = h->scroll;
	h->dragging = false;
	h->pressed = k;
	if (k >= 0)
		repaint(h, to_surf(h, h->item[k].r));
	return true;
}
