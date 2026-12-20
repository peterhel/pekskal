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
	c->w = c->pw = w;
	c->h = c->ph = h;
}

void pk_comp_set_rot(struct pk_comp *c, int q)
{
	q &= 3;
	if (q == c->rot)
		return;
	c->rot = q;
	c->w = q & 1 ? c->ph : c->pw;
	c->h = q & 1 ? c->pw : c->ph;
	/* Skadorna är i den gamla vridningens koordinater: allt målas om, i båda buffertarna. */
	c->cur.n = c->prev.n = 0;
	pk_comp_damage_all(c);
}

void pk_comp_to_phys(const struct pk_comp *c, int x, int y, int *px, int *py)
{
	switch (c->rot) {
	case 1: *px = c->pw - 1 - y, *py = x; break;
	case 2: *px = c->pw - 1 - x, *py = c->ph - 1 - y; break;
	case 3: *px = y, *py = c->ph - 1 - x; break;
	default: *px = x, *py = y; break;
	}
}

void pk_comp_from_phys(const struct pk_comp *c, int px, int py, int *x, int *y)
{
	switch (c->rot) {
	case 1: *x = py, *y = c->pw - 1 - px; break;
	case 2: *x = c->pw - 1 - px, *y = c->ph - 1 - py; break;
	case 3: *x = c->ph - 1 - py, *y = px; break;
	default: *x = px, *y = py; break;
	}
}

struct pk_rect pk_comp_rect_to_phys(const struct pk_comp *c, struct pk_rect r)
{
	switch (c->rot) {
	case 1: return (struct pk_rect){ c->pw - r.y - r.h, r.x, r.h, r.w };
	case 2: return (struct pk_rect){ c->pw - r.x - r.w, c->ph - r.y - r.h, r.w, r.h };
	case 3: return (struct pk_rect){ r.y, c->ph - r.x - r.w, r.h, r.w };
	default: return r;
	}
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
	s->fb = (struct pk_fb){ px, w, h, w };
	s->src = NULL;
	s->access = NULL;
	s->rect = (struct pk_rect){ x, y, w, h };
	s->visible = false;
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
	*sx = x - s->rect.x;
	*sy = y - s->rect.y;
}

void pk_surface_to_screen(const struct pk_surface *s, int sx, int sy, int *x, int *y)
{
	*x = s->rect.x + sx;
	*y = s->rect.y + sy;
}

struct pk_fb *pk_surface_fb(struct pk_comp *c, enum pk_surface_id id)
{
	return &c->surf[id].fb;
}

void pk_surface_set_src(struct pk_comp *c, enum pk_surface_id id, const struct pk_fb *src,
			void (*access)(void *data, bool start), void *access_data)
{
	struct pk_surface *s = &c->surf[id];
	s->src = src;
	s->access = src ? access : NULL;
	s->access_data = access_data;
}

void pk_surface_damage(struct pk_comp *c, enum pk_surface_id id, struct pk_rect r)
{
	struct pk_surface *s = &c->surf[id];
	if (!s->visible)
		return;
	r = pk_rect_intersect(r, (struct pk_rect){ 0, 0, s->fb.w, s->fb.h });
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

/* r i skärmens koordinater, målad på panelen. */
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
		pk_fb_fill(dst, pk_comp_rect_to_phys(c, r), c->clear);
	for (int i = first; i < PK_SURF_COUNT; i++) {
		const struct pk_surface *s = &c->surf[i];
		if (!s->visible)
			continue;
		struct pk_rect o = pk_rect_intersect(r, s->rect);
		if (pk_rect_empty(o))
			continue;
		struct pk_rect p = pk_comp_rect_to_phys(c, o);
		pk_fb_blit_turn(dst, p.x, p.y, s->src ? s->src : &s->fb, (struct pk_rect){ o.x - s->rect.x, o.y - s->rect.y, o.w, o.h }, c->rot);
	}
}

/* Börja eller sluta läsa de synliga ytornas src. */
static void access(const struct pk_comp *c, bool start)
{
	for (int i = 0; i < PK_SURF_COUNT; i++) {
		const struct pk_surface *s = &c->surf[i];
		if (s->visible && s->access)
			s->access(s->access_data, start);
	}
}

void pk_comp_paint(struct pk_comp *c, struct pk_fb *dst)
{
	struct pk_damage all = c->cur;
	for (int i = 0; i < c->prev.n; i++)
		pk_damage_add(&all, c->prev.r[i]);
	if (all.n)
		access(c, true);
	for (int i = 0; i < all.n; i++)
		paint_rect(c, dst, all.r[i]);
	if (all.n)
		access(c, false);
	c->prev = c->cur;
	c->cur.n = 0;
}

void pk_comp_compose(const struct pk_comp *c, struct pk_fb *dst)
{
	access(c, true);
	paint_rect(c, dst, screen(c));
	access(c, false);
}
