#include "surface.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

void pk_damage_add(struct pk_damage *d, struct pk_rect r)
{
	if (pk_rect_empty(r))
		return;
	for (int i = 0; i < d->n; i++)
		if (pk_rect_contains(d->r[i], r))
			return;
	if (d->n == PK_DAMAGE_MAX) {
		struct pk_rect all = r;
		for (int i = 0; i < d->n; i++)
			all = pk_rect_union(all, d->r[i]);
		d->r[0] = all;
		d->n = 1;
		return;
	}
	d->r[d->n++] = r;
}

void pk_comp_init(struct pk_comp *c, int w, int h)
{
	memset(c, 0, sizeof(*c));
	c->w = w;
	c->h = h;
}

void pk_comp_finish(struct pk_comp *c)
{
	for (int i = 0; i < PK_SURF_COUNT; i++)
		free(c->surf[i].fb.px);
	memset(c->surf, 0, sizeof(c->surf));
}

static struct pk_rect screen(const struct pk_comp *c)
{
	return (struct pk_rect){ 0, 0, c->w, c->h };
}

static void damage(struct pk_comp *c, struct pk_rect r)
{
	r = pk_rect_intersect(r, screen(c));
	if (pk_rect_empty(r))
		return;
	pk_damage_add(&c->cur, r);
	c->seq++;
}

int pk_surface_alloc(struct pk_comp *c, enum pk_surface_id id, int x, int y, int w, int h)
{
	return pk_surface_alloc_rot(c, id, x, y, w, h, false);
}

int pk_surface_alloc_rot(struct pk_comp *c, enum pk_surface_id id, int x, int y, int w, int h, bool rot)
{
	struct pk_surface *s = &c->surf[id];
	uint32_t *px = calloc((size_t)w * h, sizeof(uint32_t));
	if (!px)
		return -1;
	/* Egna ytbilder ska inte swappas ut och läsas in vid ett tryck. */
	if (c->lock && mlock(px, (size_t)w * h * sizeof(uint32_t)))
		fprintf(stderr, "pekskal: mlock av yta %d: %s\n", (int)id, strerror(errno));
	if (s->visible)
		damage(c, s->rect);
	free(s->fb.px);
	s->fb = rot ? (struct pk_fb){ px, h, w, h } : (struct pk_fb){ px, w, h, w };
	s->rect = (struct pk_rect){ x, y, w, h };
	s->visible = false;
	s->rot = rot;
	return 0;
}

void pk_surface_free(struct pk_comp *c, enum pk_surface_id id)
{
	struct pk_surface *s = &c->surf[id];
	if (s->visible)
		damage(c, s->rect);
	free(s->fb.px);
	*s = (struct pk_surface){ 0 };
}

void pk_surface_from_screen(const struct pk_surface *s, int x, int y, int *sx, int *sy)
{
	x -= s->rect.x;
	y -= s->rect.y;
	*sx = s->rot ? y : x;
	*sy = s->rot ? s->rect.w - 1 - x : y;
}

void pk_surface_to_screen(const struct pk_surface *s, int sx, int sy, int *x, int *y)
{
	*x = s->rect.x + (s->rot ? s->rect.w - 1 - sy : sx);
	*y = s->rect.y + (s->rot ? sx : sy);
}

struct pk_fb *pk_surface_fb(struct pk_comp *c, enum pk_surface_id id)
{
	return &c->surf[id].fb;
}

void pk_surface_damage(struct pk_comp *c, enum pk_surface_id id, struct pk_rect r)
{
	struct pk_surface *s = &c->surf[id];
	if (!s->visible)
		return;
	r = pk_rect_intersect(r, (struct pk_rect){ 0, 0, s->fb.w, s->fb.h });
	if (s->rot)
		r = (struct pk_rect){ s->rect.w - r.y - r.h, r.x, r.h, r.w };
	r.x += s->rect.x;
	r.y += s->rect.y;
	damage(c, r);
}

void pk_surface_set_visible(struct pk_comp *c, enum pk_surface_id id, bool visible)
{
	struct pk_surface *s = &c->surf[id];
	if (s->visible == visible || !s->fb.px)
		return;
	s->visible = visible;
	damage(c, s->rect);
}

void pk_comp_damage_all(struct pk_comp *c)
{
	damage(c, screen(c));
}

bool pk_comp_has_damage(const struct pk_comp *c)
{
	return c->cur.n > 0;
}

static void paint_rect(const struct pk_comp *c, struct pk_fb *dst, struct pk_rect r)
{
	/* Bakifrån: hitta den lägsta ytan som täcker allt, så slipper vi rensa under den. */
	int first = 0;
	for (int i = PK_SURF_COUNT - 1; i >= 0; i--) {
		const struct pk_surface *s = &c->surf[i];
		if (s->visible && pk_rect_contains(s->rect, r)) {
			first = i;
			break;
		}
	}
	const struct pk_surface *f = &c->surf[first];
	if (!(f->visible && pk_rect_contains(f->rect, r)))
		pk_fb_fill(dst, r, c->clear);
	for (int i = first; i < PK_SURF_COUNT; i++) {
		const struct pk_surface *s = &c->surf[i];
		if (!s->visible)
			continue;
		struct pk_rect o = pk_rect_intersect(r, s->rect);
		if (pk_rect_empty(o))
			continue;
		int lx = o.x - s->rect.x, ly = o.y - s->rect.y;
		if (s->rot)
			pk_fb_blit_rot(dst, o.x, o.y, &s->fb, (struct pk_rect){ ly, s->rect.w - lx - o.w, o.h, o.w });
		else
			pk_fb_blit(dst, o.x, o.y, &s->fb, (struct pk_rect){ lx, ly, o.w, o.h });
	}
}

void pk_comp_paint(struct pk_comp *c, struct pk_fb *dst)
{
	struct pk_damage all = c->cur;
	for (int i = 0; i < c->prev.n; i++)
		pk_damage_add(&all, c->prev.r[i]);
	for (int i = 0; i < all.n; i++)
		paint_rect(c, dst, all.r[i]);
	c->prev = c->cur;
	c->cur.n = 0;
}

void pk_comp_compose(const struct pk_comp *c, struct pk_fb *dst)
{
	paint_rect(c, dst, screen(c));
}
