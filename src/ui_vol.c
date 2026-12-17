#include "ui_vol.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

#define BAR_BG pk_rgb(0x18, 0x18, 0x18)
#define TRACK_BG pk_rgb(0x50, 0x50, 0x50)
#define FILL pk_rgb(0x30, 0x90, 0xe0)
#define FILL_MUTED pk_rgb(0x80, 0x80, 0x80)
#define TEXT_FG pk_rgb(0xff, 0xff, 0xff)
#define TEXT_MM 5.0

static void draw(struct pk_volbar *b)
{
	struct pk_fb *fb = pk_surface_fb(b->comp, PK_SURF_VOL);
	struct pk_rect all = { 0, 0, b->rect.w, b->rect.h }, t = b->track;
	pk_fb_fill(fb, all, BAR_BG);
	pk_fb_fill(fb, t, TRACK_BG);
	int w = t.w * b->pct / 100;
	pk_fb_fill(fb, (struct pk_rect){ t.x, t.y, w, t.h }, b->muted ? FILL_MUTED : FILL);
	char s[16];
	if (b->muted)
		snprintf(s, sizeof(s), "tyst");
	else
		snprintf(s, sizeof(s), "%d %%", b->pct);
	pk_font_draw_centered(b->font, b->text_px, fb, t, s, TEXT_FG);
	pk_surface_damage(b->comp, PK_SURF_VOL, all);
}

static int layout(struct pk_volbar *b, const struct pk_metrics *m, int y)
{
	b->m = *m;
	b->rect = (struct pk_rect){ 0, y, m->w_px, pk_mm_to_px_y(m, PK_VOLBAR_H_MM) };
	int px = pk_mm_to_px_x(m, PK_VOLBAR_PAD_MM), py = pk_mm_to_px_y(m, PK_VOLBAR_PAD_MM);
	b->track = (struct pk_rect){ px, py, b->rect.w - 2 * px, b->rect.h - 2 * py };
	return pk_surface_alloc(b->comp, PK_SURF_VOL, b->rect.x, b->rect.y, b->rect.w, b->rect.h);
}

int pk_volbar_init(struct pk_volbar *b, struct pk_comp *comp, struct pk_font *font,
		   const struct pk_metrics *m, int y)
{
	memset(b, 0, sizeof(*b));
	b->comp = comp;
	b->font = font;
	b->m = *m;
	b->slot = -1;
	b->text_px = pk_mm_to_px_y(m, TEXT_MM);
	return layout(b, m, y);
}

int pk_volbar_set_metrics(struct pk_volbar *b, const struct pk_metrics *m, int y)
{
	bool vis = pk_volbar_visible(b);
	if (layout(b, m, y)) {
		b->hide_at = 0;
		return -1;
	}
	if (vis) {
		draw(b);
		pk_surface_set_visible(b->comp, PK_SURF_VOL, true);
	}
	return 0;
}

bool pk_volbar_visible(const struct pk_volbar *b)
{
	return b->comp->surf[PK_SURF_VOL].visible;
}

void pk_volbar_set(struct pk_volbar *b, int pct, bool muted)
{
	if (b->pct == pct && b->muted == muted)
		return;
	b->pct = pct;
	b->muted = muted;
	if (pk_volbar_visible(b))
		draw(b);
}

void pk_volbar_show(struct pk_volbar *b, int pct, bool muted, uint64_t now_us)
{
	b->hide_at = now_us + PK_VOLBAR_SHOW_US;
	if (pk_volbar_visible(b)) {
		pk_volbar_set(b, pct, muted);
		return;
	}
	b->pct = pct;
	b->muted = muted;
	pk_surface_set_visible(b->comp, PK_SURF_VOL, true);
	draw(b);
}

/* Nivån under x: stapelns ändar ger 0 och 100. */
static int pct_at(const struct pk_volbar *b, int x)
{
	int x0 = b->rect.x + b->track.x, w = b->track.w;
	if (w < 2 || x <= x0)
		return 0;
	if (x >= x0 + w - 1)
		return 100;
	return ((x - x0) * 100 + (w - 1) / 2) / (w - 1);
}

bool pk_volbar_touch(struct pk_volbar *b, const struct pk_touch_event *ev, uint64_t now_us, int *pct)
{
	*pct = -1;
	if (ev->type == PK_TOUCH_DOWN) {
		if (b->slot >= 0 || !pk_volbar_visible(b) ||
		    !pk_rect_contains(b->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
			return false;
		b->slot = ev->slot;
	} else if (ev->slot != b->slot) {
		return false;
	}
	if (ev->type == PK_TOUCH_UP) {
		b->slot = -1;
		b->hide_at = now_us + PK_VOLBAR_SHOW_US;
		return true;
	}
	*pct = pct_at(b, ev->x);
	return true;
}

uint64_t pk_volbar_deadline(const struct pk_volbar *b)
{
	return pk_volbar_visible(b) && b->slot < 0 ? b->hide_at : 0;
}

void pk_volbar_tick(struct pk_volbar *b, uint64_t now_us)
{
	uint64_t d = pk_volbar_deadline(b);
	if (d && now_us >= d)
		pk_surface_set_visible(b->comp, PK_SURF_VOL, false);
}
