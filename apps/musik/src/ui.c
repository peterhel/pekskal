#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define C_BG 0x161616
#define C_HEAD 0x262626
#define C_SEP 0x2c2c2c
#define C_TEXT 0xf0f0f0
#define C_SUB 0x9a9a9a
#define C_PLAYER 0x1e2a30
#define C_TRACK 0x45545c
#define C_ACCENT 0x4fc3f7

/* Tidstexternas bredd på var sida om tidslinjens stapel. */
#define MU_TIME_W_MM 14.0

double mu_ui_px_per_mm(const struct mu_ui *ui)
{
	return (double)ui->m.w_px / ui->m.w_mm;
}

void mu_ui_damage(struct mu_ui *ui, struct pk_rect r)
{
	ui->damage = pk_rect_union(ui->damage, pk_rect_intersect(r, (struct pk_rect){ 0, 0, ui->w, ui->h }));
}

int mu_ui_layout(struct mu_ui *ui, const struct pk_metrics *m, struct pk_font *font, int w, int h)
{
	ui->m = *m;
	ui->font = font;
	ui->w = w;
	ui->h = h;
	double w_mm = w * (double)m->w_mm / m->w_px, h_mm = h * (double)m->h_mm / m->h_px;
	if (w_mm < MU_MIN_W_MM || h_mm < MU_MIN_H_MM)
		return -1;
	ui->text_px = pk_mm_to_px_y(m, 3.6);
	ui->sub_px = pk_mm_to_px_y(m, 2.8);
	ui->head_px = pk_mm_to_px_y(m, 4.0);
	ui->row_h = pk_mm_to_px_y(m, MU_ROW_MM);

	double ctrl_y = h_mm - MU_CTRL_MM, info_y = ctrl_y - MU_INFO_MM, seek_y = info_y - MU_SEEK_MM;
	ui->header = pk_mm_rect(m, 0, 0, w_mm, MU_HEADER_MM);
	ui->list = pk_mm_rect(m, 0, MU_HEADER_MM, w_mm, seek_y - MU_HEADER_MM);
	ui->seek = pk_mm_rect(m, 0, seek_y, w_mm, MU_SEEK_MM);
	ui->info = pk_mm_rect(m, 0, info_y, w_mm, MU_INFO_MM);
	ui->ctrl = pk_mm_rect(m, 0, ctrl_y, w_mm, MU_CTRL_MM);
	/* Kanterna avrundas var för sig: sista delen går ända ned även om h_mm avrundats. */
	ui->ctrl.h = h - ui->ctrl.y;
	ui->list.w = ui->header.w = ui->seek.w = ui->info.w = ui->ctrl.w = w;
	ui->player = pk_rect_union(ui->seek, ui->ctrl);

	struct pk_zones *z = &ui->zones;
	pk_zones_clear(z);
	double third = w_mm / 3;
	int r = 0;
	r |= pk_zones_add(z, m, MU_HIT_BACK, 0, 0, MU_BACK_W_MM, MU_HEADER_MM);
	r |= pk_zones_add(z, m, MU_HIT_PREV, 0, ctrl_y, third, MU_CTRL_MM);
	r |= pk_zones_add(z, m, MU_HIT_PLAY, third, ctrl_y, third, MU_CTRL_MM);
	r |= pk_zones_add(z, m, MU_HIT_NEXT, 2 * third, ctrl_y, w_mm - 2 * third, MU_CTRL_MM);
	r |= pk_zones_add(z, m, MU_HIT_SEEK, 0, seek_y, w_mm, MU_SEEK_MM);
	if (r)
		return -1;
	ui->scroll = 0;
	ui->damage = (struct pk_rect){ 0, 0, w, h };
	return 0;
}

static int max_scroll(const struct mu_ui *ui)
{
	int n = ui->items ? ui->items->n : 0;
	int s = n * ui->row_h - ui->list.h;
	return s > 0 ? s : 0;
}

static void copy(char *dst, size_t n, const char *s)
{
	if (dst != s)
		snprintf(dst, n, "%s", s ? s : "");
}

void mu_ui_set_list(struct mu_ui *ui, const char *title, bool back, const struct mu_list *items,
		    const char *status, int scroll)
{
	copy(ui->title, sizeof(ui->title), title);
	copy(ui->status, sizeof(ui->status), status);
	ui->back = back;
	ui->items = items;
	ui->scroll = 0;
	mu_ui_scroll(ui, -scroll);
	mu_ui_damage(ui, ui->header);
	mu_ui_damage(ui, ui->list);
}

void mu_ui_set_status(struct mu_ui *ui, const char *status)
{
	copy(ui->status, sizeof(ui->status), status);
	mu_ui_damage(ui, ui->list);
}

void mu_ui_scroll(struct mu_ui *ui, double dy)
{
	int s = ui->scroll - (int)lround(dy), max = max_scroll(ui);
	s = s < 0 ? 0 : s > max ? max : s;
	if (s != ui->scroll) {
		ui->scroll = s;
		mu_ui_damage(ui, ui->list);
	}
}

void mu_ui_set_now(struct mu_ui *ui, const char *title, const char *sub)
{
	if (strcmp(ui->now_title, title ? title : "") || strcmp(ui->now_sub, sub ? sub : "")) {
		copy(ui->now_title, sizeof(ui->now_title), title);
		copy(ui->now_sub, sizeof(ui->now_sub), sub);
		mu_ui_damage(ui, ui->info);
	}
}

void mu_ui_set_state(struct mu_ui *ui, bool active, bool paused, double dur)
{
	if (active != ui->active || paused != ui->paused)
		mu_ui_damage(ui, ui->ctrl);
	if (active != ui->active || dur != ui->dur)
		mu_ui_damage(ui, ui->seek);
	ui->active = active;
	ui->paused = paused;
	ui->dur = dur;
	if (!active)
		mu_ui_set_pos(ui, 0);
}

static struct pk_rect bar(const struct mu_ui *ui)
{
	int tw = (int)lround(MU_TIME_W_MM * mu_ui_px_per_mm(ui));
	int bh = (int)lround(1.2 * mu_ui_px_per_mm(ui));
	return (struct pk_rect){ ui->seek.x + tw, ui->seek.y + (ui->seek.h - bh) / 2,
				 ui->seek.w - 2 * tw, bh };
}

static int fill_px(const struct mu_ui *ui, double pos)
{
	if (ui->dur <= 0)
		return 0;
	double f = pos / ui->dur;
	f = f < 0 ? 0 : f > 1 ? 1 : f;
	return (int)(f * bar(ui).w);
}

void mu_ui_set_pos(struct mu_ui *ui, double pos)
{
	if (ui->dur > 0 && ((long)pos != (long)ui->pos || fill_px(ui, pos) != fill_px(ui, ui->pos)))
		mu_ui_damage(ui, ui->seek);
	ui->pos = pos;
}

/* ---- ritning ---- */

static void fmt_time(char *buf, size_t n, double s)
{
	long t = s > 0 ? (long)s : 0;
	if (t >= 3600)
		snprintf(buf, n, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
	else
		snprintf(buf, n, "%ld:%02ld", t / 60, t % 60);
}

/* Texten med baslinjen y från x, kortad med … om den är bredare än maxw. */
static void text_fit(struct mu_ui *ui, struct pk_fb *fb, struct pk_rect clip, int size, int x, int y,
		     int maxw, const char *s, uint32_t color)
{
	if (pk_font_width(ui->font, size, s) <= maxw) {
		pk_font_draw(ui->font, size, fb, clip, x, y, s, color);
		return;
	}
	const char *ell = "…";
	int room = maxw - pk_font_width(ui->font, size, ell);
	char buf[512];
	size_t n = 0;
	for (const char *p = s; *p;) {
		const char *q = p;
		uint32_t cp = pk_utf8_next(&q);
		int a = pk_font_advance(ui->font, size, cp);
		if (a > room || n + (q - p) + 4 > sizeof(buf))
			break;
		room -= a;
		memcpy(buf + n, p, q - p);
		n += q - p;
		p = q;
	}
	memcpy(buf + n, ell, strlen(ell) + 1);
	pk_font_draw(ui->font, size, fb, clip, x, y, buf, color);
}

static int baseline(struct mu_ui *ui, int size, int top, int h)
{
	int asc, desc;
	pk_font_vmetrics(ui->font, size, &asc, &desc);
	return top + (h - (asc + desc)) / 2 + asc;
}

static void draw_header(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect r = ui->header;
	pk_fb_fill(fb, r, C_HEAD);
	int pad = pk_mm_to_px_x(&ui->m, MU_PAD_MM), x = r.x + pad;
	if (ui->back) {
		struct pk_rect b = ui->zones.z[0].px;
		pk_font_draw_centered(ui->font, ui->head_px, fb, (struct pk_rect){ b.x, b.y, b.w, b.h },
				      "‹ Tillbaka", C_ACCENT);
		x = b.x + b.w + pad / 2;
	}
	text_fit(ui, fb, r, ui->head_px, x, baseline(ui, ui->head_px, r.y, r.h), r.x + r.w - pad - x,
		 ui->title, C_TEXT);
}

static void draw_list(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect r = ui->list;
	pk_fb_fill(fb, r, C_BG);
	int pad = pk_mm_to_px_x(&ui->m, MU_PAD_MM);
	int n = ui->items ? ui->items->n : 0;
	if (!n) {
		/* Statusraden(-raderna) centrerade. */
		char buf[sizeof(ui->status)];
		copy(buf, sizeof(buf), ui->status);
		int lines = 1;
		for (char *p = buf; *p; p++)
			lines += *p == '\n';
		int lh = ui->row_h * 2 / 3, y = r.y + (r.h - lines * lh) / 2;
		for (char *s = buf; s; y += lh) {
			char *nl = strchr(s, '\n');
			if (nl)
				*nl = 0;
			pk_font_draw_centered(ui->font, ui->text_px, fb, (struct pk_rect){ r.x, y, r.w, lh }, s,
					      C_SUB);
			s = nl ? nl + 1 : NULL;
		}
		return;
	}
	int asc, desc, sasc, sdesc;
	pk_font_vmetrics(ui->font, ui->text_px, &asc, &desc);
	pk_font_vmetrics(ui->font, ui->sub_px, &sasc, &sdesc);
	for (int i = ui->scroll / ui->row_h; i < n; i++) {
		int y = r.y + i * ui->row_h - ui->scroll;
		if (y >= r.y + r.h)
			break;
		struct pk_rect row = pk_rect_intersect((struct pk_rect){ r.x, y, r.w, ui->row_h }, r);
		const struct mu_item *it = &ui->items->v[i];
		int maxw = r.w - 2 * pad;
		if (it->sub[0]) {
			int top = y + (ui->row_h - (asc + desc + sasc + sdesc)) / 2;
			text_fit(ui, fb, row, ui->text_px, r.x + pad, top + asc, maxw, it->title, C_TEXT);
			text_fit(ui, fb, row, ui->sub_px, r.x + pad, top + asc + desc + sasc, maxw, it->sub, C_SUB);
		} else {
			text_fit(ui, fb, row, ui->text_px, r.x + pad, baseline(ui, ui->text_px, y, ui->row_h),
				 maxw, it->title, C_TEXT);
		}
		pk_fb_fill(fb, pk_rect_intersect((struct pk_rect){ r.x + pad, y + ui->row_h - 1, r.w - 2 * pad, 1 }, r),
			   C_SEP);
	}
}

static void draw_seek(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect r = ui->seek, b = bar(ui);
	pk_fb_fill(fb, r, C_PLAYER);
	if (!ui->active)
		return;
	if (ui->dur <= 0) { /* direktsändning: ingen tidslinje, ingen längd */
		pk_font_draw_centered(ui->font, ui->sub_px, fb, r, "Direkt", C_SUB);
		return;
	}
	pk_fb_fill(fb, b, C_TRACK);
	int f = fill_px(ui, ui->pos);
	pk_fb_fill(fb, (struct pk_rect){ b.x, b.y, f, b.h }, C_ACCENT);
	char t[32];
	fmt_time(t, sizeof(t), ui->pos);
	pk_font_draw_centered(ui->font, ui->sub_px, fb, (struct pk_rect){ r.x, r.y, b.x - r.x, r.h }, t, C_SUB);
	fmt_time(t, sizeof(t), ui->dur);
	pk_font_draw_centered(ui->font, ui->sub_px, fb,
			      (struct pk_rect){ b.x + b.w, r.y, r.x + r.w - b.x - b.w, r.h }, t, C_SUB);
}

static void draw_info(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect r = ui->info;
	pk_fb_fill(fb, r, C_PLAYER);
	int pad = pk_mm_to_px_x(&ui->m, MU_PAD_MM), maxw = r.w - 2 * pad;
	if (!ui->now_title[0]) {
		pk_font_draw_centered(ui->font, ui->sub_px, fb, r, "Inget spelas", C_SUB);
		return;
	}
	int asc, desc, sasc, sdesc;
	pk_font_vmetrics(ui->font, ui->text_px, &asc, &desc);
	pk_font_vmetrics(ui->font, ui->sub_px, &sasc, &sdesc);
	int top = r.y + (r.h - (asc + desc + sasc + sdesc)) / 2;
	text_fit(ui, fb, r, ui->text_px, r.x + pad, top + asc, maxw, ui->now_title, C_TEXT);
	text_fit(ui, fb, r, ui->sub_px, r.x + pad, top + asc + desc + sasc, maxw, ui->now_sub, C_SUB);
}

/* Triangel med spetsen åt höger (dir = 1) eller vänster (dir = -1), höjd 2s, centrerad i (cx, cy). */
static void tri(struct pk_fb *fb, int cx, int cy, int s, int dir, uint32_t c)
{
	int len = s * 7 / 4;
	for (int dy = -s; dy <= s; dy++) {
		int w = len * (s - (dy < 0 ? -dy : dy)) / s;
		int x = dir > 0 ? cx - len / 2 : cx + len / 2 - w;
		pk_fb_fill(fb, (struct pk_rect){ x, cy + dy, w, 1 }, c);
	}
}

static void draw_ctrl(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect r = ui->ctrl;
	pk_fb_fill(fb, r, C_PLAYER);
	uint32_t c = ui->active ? C_TEXT : C_SUB;
	int s = pk_mm_to_px_y(&ui->m, 2.5), bw = s / 3 > 1 ? s / 3 : 2;
	for (int i = 0; i < ui->zones.n; i++) {
		const struct pk_zone *z = &ui->zones.z[i];
		int cx = z->px.x + z->px.w / 2, cy = z->px.y + z->px.h / 2;
		switch (z->id) {
		case MU_HIT_PREV:
			pk_fb_fill(fb, (struct pk_rect){ cx - s * 7 / 8 - bw, cy - s, bw, 2 * s + 1 }, c);
			tri(fb, cx, cy, s, -1, c);
			break;
		case MU_HIT_NEXT:
			tri(fb, cx, cy, s, 1, c);
			pk_fb_fill(fb, (struct pk_rect){ cx + s * 7 / 8, cy - s, bw, 2 * s + 1 }, c);
			break;
		case MU_HIT_PLAY:
			if (ui->active && !ui->paused) {
				pk_fb_fill(fb, (struct pk_rect){ cx - s * 3 / 4, cy - s, s / 2, 2 * s + 1 }, C_ACCENT);
				pk_fb_fill(fb, (struct pk_rect){ cx + s / 4, cy - s, s / 2, 2 * s + 1 }, C_ACCENT);
			} else {
				tri(fb, cx + s / 6, cy, s * 5 / 4, 1, ui->active ? C_ACCENT : c);
			}
			break;
		}
	}
}

void mu_ui_render(struct mu_ui *ui, struct pk_fb *fb)
{
	struct pk_rect d = ui->damage;
	if (pk_rect_empty(d))
		return;
	struct {
		struct pk_rect r;
		void (*draw)(struct mu_ui *, struct pk_fb *);
	} parts[] = {
		{ ui->header, draw_header }, { ui->list, draw_list }, { ui->seek, draw_seek },
		{ ui->info, draw_info },     { ui->ctrl, draw_ctrl },
	};
	for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
		if (!pk_rect_empty(pk_rect_intersect(parts[i].r, d))) {
			parts[i].draw(ui, fb);
			ui->damage = pk_rect_union(ui->damage, parts[i].r);
		}
}

enum mu_hit mu_ui_hit(const struct mu_ui *ui, int x, int y, int *row, double *frac)
{
	const struct pk_zone *z = pk_zones_hit(&ui->zones, x, y);
	if (z) {
		if (z->id == MU_HIT_BACK && !ui->back)
			z = NULL;
		else if (z->id == MU_HIT_SEEK) {
			if (!ui->active || ui->dur <= 0)
				return MU_HIT_NONE;
			struct pk_rect b = bar(ui);
			double f = (double)(x - b.x) / b.w;
			*frac = f < 0 ? 0 : f > 1 ? 1 : f;
			return MU_HIT_SEEK;
		}
		if (z)
			return z->id;
	}
	if (pk_rect_contains(ui->list, (struct pk_rect){ x, y, 1, 1 }) && ui->items) {
		int i = (y - ui->list.y + ui->scroll) / ui->row_h;
		if (i < ui->items->n) {
			*row = i;
			return MU_HIT_ROW;
		}
	}
	return MU_HIT_NONE;
}
