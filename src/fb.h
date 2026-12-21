/* Pixelbuffertar och rektanglar. XRGB8888, ingen alfa. */
#ifndef PK_FB_H
#define PK_FB_H

#include <stdbool.h>
#include <stdint.h>

struct pk_rect {
	int x, y, w, h;
};

/* En CPU-buffert. stride räknas i pixlar, inte byte. */
struct pk_fb {
	uint32_t *px;
	int w, h, stride;
};

static inline uint32_t pk_rgb(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

static inline uint32_t *pk_fb_at(const struct pk_fb *fb, int x, int y)
{
	return fb->px + (long)y * fb->stride + x;
}

bool pk_rect_empty(struct pk_rect r);
struct pk_rect pk_rect_intersect(struct pk_rect a, struct pk_rect b);
struct pk_rect pk_rect_union(struct pk_rect a, struct pk_rect b); /* omslutande */
bool pk_rect_contains(struct pk_rect outer, struct pk_rect inner);

/* Fyll r (klipps mot bufferten). */
void pk_fb_fill(struct pk_fb *fb, struct pk_rect r, uint32_t color);
/* Kopiera src-rektangeln sr till dst med övre vänstra hörnet i (dx, dy). Ingen klippning. */
void pk_fb_blit(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr);
/*
 * Kopiera src-rektangeln sr vridd 90° medurs till dst: (sr.x, sr.y) hamnar i dst-rektangelns
 * övre högra hörn (dx + sr.h - 1, dy), och dst-rektangeln är sr.h x sr.w. Ingen klippning.
 */
void pk_fb_blit_rot(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr);
/*
 * Kopiera src-rektangeln sr vriden q kvartsvarv medurs till dst-rektangeln med övre vänstra hörnet
 * i (dx, dy): q = 0 som pk_fb_blit, 1 som pk_fb_blit_rot, 2 upp och ned ((sr.x, sr.y) i nedre
 * högra hörnet), 3 moturs ((sr.x, sr.y) i nedre vänstra hörnet). Udda q: dst-rektangeln är
 * sr.h x sr.w. Ingen klippning.
 */
void pk_fb_blit_turn(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr, int q);
/*
 * Som pk_fb_blit_turn, men källan är src uppskalad (eller nedskalad) till sw x sh med närmaste
 * granne, och sr är en rektangel i den skalade bilden. Den skalade bildens (x, y) är src:s
 * ((2x + 1) * src->w / (2 * sw), samma för y); vid heltalsskala k alltså (x / k, y / k).
 * dst skrivs rad för rad förbi cachen (streaming stores, för en write-combined dumb buffer), och
 * heltalsskala 2, 3 och 4 längs dst-raden går med SSE2. Ingen klippning.
 */
void pk_fb_blit_turn_scaled(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, int sw, int sh,
			    struct pk_rect sr, int q);
/* Skriv bufferten som binär PPM (P6). 0 vid lyckat, -1 annars. */
int pk_fb_write_ppm(const struct pk_fb *fb, const char *path);

#endif
