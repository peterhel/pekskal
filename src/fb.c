#include "fb.h"

#include <stdio.h>
#include <string.h>

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

bool pk_rect_empty(struct pk_rect r)
{
	return r.w <= 0 || r.h <= 0;
}

struct pk_rect pk_rect_intersect(struct pk_rect a, struct pk_rect b)
{
	int x0 = imax(a.x, b.x), y0 = imax(a.y, b.y);
	int x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
	if (x1 <= x0 || y1 <= y0)
		return (struct pk_rect){ 0, 0, 0, 0 };
	return (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 };
}

struct pk_rect pk_rect_union(struct pk_rect a, struct pk_rect b)
{
	if (pk_rect_empty(a))
		return b;
	if (pk_rect_empty(b))
		return a;
	int x0 = imin(a.x, b.x), y0 = imin(a.y, b.y);
	int x1 = imax(a.x + a.w, b.x + b.w), y1 = imax(a.y + a.h, b.y + b.h);
	return (struct pk_rect){ x0, y0, x1 - x0, y1 - y0 };
}

bool pk_rect_contains(struct pk_rect o, struct pk_rect i)
{
	return i.x >= o.x && i.y >= o.y && i.x + i.w <= o.x + o.w && i.y + i.h <= o.y + o.h;
}

void pk_fb_fill(struct pk_fb *fb, struct pk_rect r, uint32_t color)
{
	r = pk_rect_intersect(r, (struct pk_rect){ 0, 0, fb->w, fb->h });
	for (int y = r.y; y < r.y + r.h; y++) {
		uint32_t *p = pk_fb_at(fb, r.x, y);
		for (int x = 0; x < r.w; x++)
			p[x] = color;
	}
}

void pk_fb_blit(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	for (int y = 0; y < sr.h; y++)
		memcpy(pk_fb_at(dst, dx, dy + y), pk_fb_at(src, sr.x, sr.y + y),
		       (size_t)sr.w * sizeof(uint32_t));
}

/* I rutor om ROT_TILE x ROT_TILE: källan läses kolumnvis, och en ruta ryms i cachen. Inne i rutan
 * vrids 4 x 4 bildpunkter åt gången med SSE2 (fyra läsningar, fyra skrivningar), resten en och en. */
#define ROT_TILE 32

#ifdef __SSE2__
#include <emmintrin.h>

/* a0..a3 är fyra rader om fyra bildpunkter; d[k] får kolumn k: (a0[k], a1[k], a2[k], a3[k]). */
static inline void transpose4(uint32_t *d0, uint32_t *d1, uint32_t *d2, uint32_t *d3, __m128i a0, __m128i a1,
			      __m128i a2, __m128i a3)
{
	__m128i t0 = _mm_unpacklo_epi32(a0, a1), t1 = _mm_unpacklo_epi32(a2, a3);
	__m128i t2 = _mm_unpackhi_epi32(a0, a1), t3 = _mm_unpackhi_epi32(a2, a3);
	_mm_storeu_si128((__m128i *)d0, _mm_unpacklo_epi64(t0, t1));
	_mm_storeu_si128((__m128i *)d1, _mm_unpackhi_epi64(t0, t1));
	_mm_storeu_si128((__m128i *)d2, _mm_unpacklo_epi64(t2, t3));
	_mm_storeu_si128((__m128i *)d3, _mm_unpackhi_epi64(t2, t3));
}

static inline __m128i load4(const uint32_t *p)
{
	return _mm_loadu_si128((const __m128i *)p);
}
#endif

void pk_fb_blit_rot(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	/* Källans (sx, sy) → dst (dx + sr.y + sr.h - 1 - sy, dy + sx - sr.x). */
	const long ss = src->stride, ds = dst->stride;
	for (int ty = 0; ty < sr.w; ty += ROT_TILE) {
		for (int tx = 0; tx < sr.h; tx += ROT_TILE) {
			int ey = imin(ty + ROT_TILE, sr.w), ex = imin(tx + ROT_TILE, sr.h);
			int y = ty;
#ifdef __SSE2__
			for (; y + 4 <= ey; y += 4) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + y, sr.y + sr.h - 1);
				int x = tx;
				for (; x + 4 <= ex; x += 4) {
					const uint32_t *p = s - x * ss;
					transpose4(d + x, d + ds + x, d + 2 * ds + x, d + 3 * ds + x, load4(p), load4(p - ss),
						   load4(p - 2 * ss), load4(p - 3 * ss));
				}
				for (; x < ex; x++)
					for (int k = 0; k < 4; k++)
						d[k * ds + x] = s[k - x * ss];
			}
#endif
			for (; y < ey; y++) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + y, sr.y + sr.h - 1);
				for (int x = tx; x < ex; x++)
					d[x] = s[-(long)x * ss];
			}
		}
	}
}

/* Som pk_fb_blit_rot men moturs: källans (sx, sy) → dst (dx + sy - sr.y, dy + sr.x + sr.w - 1 - sx). */
static void blit_ccw(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	const long ss = src->stride, ds = dst->stride;
	for (int ty = 0; ty < sr.w; ty += ROT_TILE) {
		for (int tx = 0; tx < sr.h; tx += ROT_TILE) {
			int ey = imin(ty + ROT_TILE, sr.w), ex = imin(tx + ROT_TILE, sr.h);
			int y = ty;
#ifdef __SSE2__
			for (; y + 4 <= ey; y += 4) {
				/* dst-raderna y..y+3 är källans kolumner c..c-3; läs dem som fyra i rad från c-3. */
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1 - y - 3, sr.y);
				int x = tx;
				for (; x + 4 <= ex; x += 4) {
					const uint32_t *p = s + x * ss;
					transpose4(d + 3 * ds + x, d + 2 * ds + x, d + ds + x, d + x, load4(p), load4(p + ss),
						   load4(p + 2 * ss), load4(p + 3 * ss));
				}
				for (; x < ex; x++)
					for (int k = 0; k < 4; k++)
						d[k * ds + x] = s[3 - k + x * ss];
			}
#endif
			for (; y < ey; y++) {
				uint32_t *d = pk_fb_at(dst, dx, dy + y);
				const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1 - y, sr.y);
				for (int x = tx; x < ex; x++)
					d[x] = s[(long)x * ss];
			}
		}
	}
}

/* Upp och ned: källans rader baklänges, nedifrån. */
static void blit_flip(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr)
{
	for (int y = 0; y < sr.h; y++) {
		uint32_t *d = pk_fb_at(dst, dx, dy + y);
		const uint32_t *s = pk_fb_at(src, sr.x + sr.w - 1, sr.y + sr.h - 1 - y);
		for (int x = 0; x < sr.w; x++)
			d[x] = s[-x];
	}
}

void pk_fb_blit_turn(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, struct pk_rect sr, int q)
{
	switch (q & 3) {
	case 0: pk_fb_blit(dst, dx, dy, src, sr); break;
	case 1: pk_fb_blit_rot(dst, dx, dy, src, sr); break;
	case 2: blit_flip(dst, dx, dy, src, sr); break;
	case 3: blit_ccw(dst, dx, dy, src, sr); break;
	}
}

int pk_fb_write_ppm(const struct pk_fb *fb, const char *path)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", fb->w, fb->h);
	for (int y = 0; y < fb->h; y++) {
		const uint32_t *p = pk_fb_at(fb, 0, y);
		for (int x = 0; x < fb->w; x++) {
			unsigned char rgb[3] = { p[x] >> 16, p[x] >> 8, p[x] };
			fwrite(rgb, 1, 3, f);
		}
	}
	return fclose(f) == 0 ? 0 : -1;
}
