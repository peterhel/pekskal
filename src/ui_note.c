#include "ui_note.h"

#include <stdio.h>
#include <string.h>

#include "font.h"

#define NOTE_BG pk_rgb(0x90, 0x10, 0x10)
#define NOTE_FG pk_rgb(0xff, 0xff, 0xff)
#define TEXT_MM 5.0

int pk_note_init(struct pk_note *n, struct pk_comp *comp, struct pk_font *font, const struct pk_metrics *m, int y)
{
	memset(n, 0, sizeof(*n));
	n->comp = comp;
	n->font = font;
	n->slot = -1;
	n->text_px = pk_mm_to_px_y(m, TEXT_MM);
	n->rect = (struct pk_rect){ 0, y, m->w_px, pk_mm_to_px_y(m, PK_NOTE_H_MM) };
	return pk_surface_alloc(comp, PK_SURF_NOTE, n->rect.x, n->rect.y, n->rect.w, n->rect.h);
}

static void draw(struct pk_note *n)
{
	struct pk_fb *fb = pk_surface_fb(n->comp, PK_SURF_NOTE);
	struct pk_rect all = { 0, 0, n->rect.w, n->rect.h };
	pk_fb_fill(fb, all, NOTE_BG);
	pk_font_draw_centered(n->font, n->text_px, fb, all, n->text, NOTE_FG);
	pk_surface_damage(n->comp, PK_SURF_NOTE, all);
}

int pk_note_set_metrics(struct pk_note *n, const struct pk_metrics *m, int y)
{
	bool vis = pk_note_visible(n);
	n->rect = (struct pk_rect){ 0, y, m->w_px, pk_mm_to_px_y(m, PK_NOTE_H_MM) };
	if (pk_surface_alloc(n->comp, PK_SURF_NOTE, n->rect.x, n->rect.y, n->rect.w, n->rect.h)) {
		n->hide_at = 0;
		return -1;
	}
	if (vis) {
		draw(n);
		pk_surface_set_visible(n->comp, PK_SURF_NOTE, true);
	}
	return 0;
}

bool pk_note_visible(const struct pk_note *n)
{
	return n->comp->surf[PK_SURF_NOTE].visible;
}

static void hide(struct pk_note *n)
{
	n->hide_at = 0;
	pk_surface_set_visible(n->comp, PK_SURF_NOTE, false);
}

void pk_note_show(struct pk_note *n, const char *text, uint64_t now_us)
{
	snprintf(n->text, sizeof(n->text), "%s", text);
	draw(n);
	pk_surface_set_visible(n->comp, PK_SURF_NOTE, true);
	n->hide_at = now_us + PK_NOTE_SHOW_US;
}

bool pk_note_touch(struct pk_note *n, const struct pk_touch_event *ev)
{
	if (ev->type != PK_TOUCH_DOWN) {
		if (ev->slot != n->slot)
			return false;
		if (ev->type == PK_TOUCH_UP)
			n->slot = -1;
		return true;
	}
	if (!pk_note_visible(n) || !pk_rect_contains(n->rect, (struct pk_rect){ ev->x, ev->y, 1, 1 }))
		return false;
	n->slot = ev->slot;
	hide(n);
	return true;
}

uint64_t pk_note_deadline(const struct pk_note *n)
{
	return pk_note_visible(n) ? n->hide_at : 0;
}

void pk_note_tick(struct pk_note *n, uint64_t now_us)
{
	if (pk_note_visible(n) && now_us >= n->hide_at)
		hide(n);
}
