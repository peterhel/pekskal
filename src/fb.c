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

/*
 * Uppskalning: rutor om SCALE_TILE x SCALE_TILE ur den uppskalade bilden skrivs först i en liten
 * buffert (den och källans rader ligger kvar i L1) och vrids sedan till dst med pk_fb_blit_turn.
 * Ur källan läses bara det som syns, en gång per ruta, och dst skrivs i samma ordning som utan skala.
 */
#define SCALE_TILE 32

/* Närmaste granne: den uppskalade bildens v (0..dn - 1) i källan (0..sn - 1), mitt i bildpunkten.
 * Vid heltalsskala k blir det v / k. */
static int scale_map(int v, int sn, int dn)
{
	return (int)((2 * (int64_t)v + 1) * sn / (2 * (int64_t)dn));
}

/* t[i] = s[(v0 + i) / k] för i < n. 2x, 3x och 4x med SSE2: fyra källpunkter blir k vektorer. */
static void scale_row_int(uint32_t *t, const uint32_t *s, int v0, int n, int k)
{
	int i = 0;
#ifdef __SSE2__
	if (k >= 2 && k <= 4) {
		for (; i < n && (v0 + i) % k; i++)
			t[i] = s[(v0 + i) / k];
		for (; i + 4 * k <= n; i += 4 * k) {
			__m128i a = load4(s + (v0 + i) / k);
			__m128i *d = (__m128i *)(t + i);
			switch (k) {
			case 2:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 1, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 2, 2)));
				break;
			case 3:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(2, 2, 1, 1)));
				_mm_storeu_si128(d + 2, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 2)));
				break;
			default:
				_mm_storeu_si128(d, _mm_shuffle_epi32(a, _MM_SHUFFLE(0, 0, 0, 0)));
				_mm_storeu_si128(d + 1, _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 1, 1, 1)));
				_mm_storeu_si128(d + 2, _mm_shuffle_epi32(a, _MM_SHUFFLE(2, 2, 2, 2)));
				_mm_storeu_si128(d + 3, _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 3)));
				break;
			}
		}
	}
#endif
	for (; i < n; i++)
		t[i] = s[(v0 + i) / k];
}

void pk_fb_blit_turn_scaled(struct pk_fb *dst, int dx, int dy, const struct pk_fb *src, int sw, int sh,
			    struct pk_rect sr, int q)
{
	if (sw == src->w && sh == src->h) {
		pk_fb_blit_turn(dst, dx, dy, src, sr, q);
		return;
	}
	q &= 3;
	int k = sw % src->w == 0 ? sw / src->w : 0; /* heltalsskala på bredden, 0 = ingen */
	uint32_t tp[SCALE_TILE * SCALE_TILE];
	int mx[SCALE_TILE];
	for (int ty = sr.y; ty < sr.y + sr.h; ty += SCALE_TILE) {
		int th = imin(SCALE_TILE, sr.y + sr.h - ty);
		for (int tx = sr.x; tx < sr.x + sr.w; tx += SCALE_TILE) {
			int tw = imin(SCALE_TILE, sr.x + sr.w - tx);
			if (!k)
				for (int i = 0; i < tw; i++)
					mx[i] = scale_map(tx + i, src->w, sw);
			int prev = -1;
			for (int j = 0; j < th; j++) {
				uint32_t *t = tp + j * SCALE_TILE;
				int row = scale_map(ty + j, src->h, sh);
				if (row == prev) { /* samma källrad som förra: samma rad i rutan */
					memcpy(t, t - SCALE_TILE, (size_t)tw * sizeof(uint32_t));
					continue;
				}
				prev = row;
				const uint32_t *s = pk_fb_at(src, 0, row);
				if (k) {
					scale_row_int(t, s, tx, tw, k);
				} else {
					for (int i = 0; i < tw; i++)
						t[i] = s[mx[i]];
				}
			}
			/* Rutans plats i dst-rektangeln, som pk_fb_blit_turn lägger sr. */
			int ox, oy;
			switch (q) {
			case 0: ox = dx + tx - sr.x, oy = dy + ty - sr.y; break;
			case 1: ox = dx + sr.y + sr.h - ty - th, oy = dy + tx - sr.x; break;
			case 2: ox = dx + sr.x + sr.w - tx - tw, oy = dy + sr.y + sr.h - ty - th; break;
			default: ox = dx + ty - sr.y, oy = dy + sr.x + sr.w - tx - tw; break;
			}
			struct pk_fb tile = { tp, tw, th, SCALE_TILE };
			pk_fb_blit_turn(dst, ox, oy, &tile, (struct pk_rect){ 0, 0, tw, th }, q);
		}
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
